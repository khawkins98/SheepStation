"""The build / dylib / GUI-session readiness facts, with exactly ONE producer each.

WHY THIS MODULE EXISTS: two tools once answered "am I ready?" -- `sheep doctor` and
`make e2e-setup` (SheepShaver/e2e/doctor.py) -- and each derived the SAME facts independently:
its own `otool`, its own `launchctl managername`, its own "is the tree configured" probe. The two
could report different verdicts about one machine, and a developer had no way to know which to
believe. #854 made these the shared facts.

Since then the second tool is gone entirely: readiness has ONE entry point, `sheep doctor`, whose
setup mode (`--fix --require e2e`, what `make e2e-setup` runs) covers what `e2e/doctor.py` used to.
This module stays the single producer of the facts below, and `readiness_e2e.py` is the single
producer of the e2e-harness-scoped ones. `e2e/tests/test_readiness_shared.py` fails if `sheep`
starts deriving one of them itself, or if a second front end reappears.

The ASSETS are deliberately checked in two different places, and that is not a disagreement:
`sheep doctor`'s `[boot]` asset lines check the pinned `assets.toml` manifest (size/md5 identity of
specific files), while its `[e2e]` lines check the harness's own `SheepShaver/e2e/assets/` slots
(ROM/ISO/disk, env-overridable). Different files, different questions.

Every check here is PURE, exactly as `preflight.py` promises for itself: it returns `Check`
objects, prints nothing, and mutates nothing.
"""

from __future__ import annotations

import os
import pwd
import shlex
import shutil
import subprocess
from dataclasses import replace
from pathlib import Path

from . import preflight as _preflight
from . import rage128ps_assets as _rage128ps
from .preflight import FAIL, OK, SCOPE_BUILD, WARN, Check

TOOLS_DIR = Path(__file__).resolve().parent.parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
UNIX_DIR = SHEEPSHAVER_DIR / "src" / "Unix"
DEFAULT_BINARY = UNIX_DIR / "SheepShaver"

# An ABSOLUTE cd: the doctor is reachable from the repo root (`tools/sheep doctor`), from
# SheepShaver/ (`make doctor`), and from anywhere on $PATH, so a repo-relative `cd` in a printed
# remedy fails for most of its readers -- it did for `make doctor`, which runs in SheepShaver/.
NS_CCACHE = TOOLS_DIR / "ns-ccache"
CONFIGURE_REMEDY = (
    f"cd {shlex.quote(str(UNIX_DIR))} && NO_CONFIGURE=1 ./autogen.sh && ./configure "
    "--enable-sdl-video --enable-sdl-audio --enable-jit --without-gtk --without-x "
    "--without-esd --with-vdeplug CPPFLAGS=-I/opt/homebrew/include "
    f"LDFLAGS=-L/opt/homebrew/lib CC=\"{shlex.quote(str(NS_CCACHE))} gcc\" "
    f"CXX=\"{shlex.quote(str(NS_CCACHE))} g++\"   "
    "(see docs/GETTING-STARTED.md#configure-and-build)")


def check_binary(binary: Path | None = None, *, require_fresh: bool = True) -> list[Check]:
    """The built-and-fresh facts, scope-tagged `[build]`.

    ONE definition of the measurement still: this delegates to `preflight.check_binary` (which
    `sheep preflight` and `sheep baseline` also call) and only re-tags the scope, so there is no
    second copy of the freshness probe to drift.
    """
    return [replace(ch, scope=SCOPE_BUILD)
            for ch in _preflight.check_binary(binary, require_fresh=require_fresh)]

# The Homebrew libraries the binary may link, and what each one buys.
DYLIBS: tuple[tuple[str, str, str], ...] = (
    ("libSDL3", "sdl3", "video/audio backend (default since 2026-06-04)"),
    ("libvdeplug", "vde", "VDE networking"),
)

# Names of every check this module can produce. The anti-divergence test uses it, and it doubles
# as the answer to "which facts are shared?" for a reader of either front end.
SHARED_CHECK_NAMES: tuple[str, ...] = (
    "configured", "binary", "build-fresh", "gui-session", "dylibs", "dylibs-present",
    "sheepssl", *(f"lib:{lib}" for lib, _, _ in DYLIBS),
)


def check_rage128ps_assets(*, deep: bool = False) -> list[Check]:
    """Report the optional ATI game-census inputs without gating ordinary boots.

    The census owns a narrower asset set than the product boot profiles.  These
    checks are WARN-only because a developer working elsewhere must not need
    proprietary games, but their remedies are complete enough to prepare the
    ATI variation before spending time on an emulator launch.
    """
    scope = "ati"
    disk = _rage128ps.resolved_games_disk().resolve()
    ndrv = _rage128ps.resolved_ndrv().resolve()
    deus = _rage128ps.resolved_optical("deus-ex").resolve()
    sacrifice = _rage128ps.resolved_optical("sacrifice").resolve()
    checks: list[Check] = []

    media = (
        ("ati-games-disk", disk, "NS_RAGE128PS_GAMES_DISK", "games-disk"),
        ("ati-deus-ex-optical", deus, "NS_RAGE128PS_DEUS_EX_OPTICAL",
         "deus-ex-optical"),
        ("ati-sacrifice-optical", sacrifice, "NS_RAGE128PS_SACRIFICE_OPTICAL",
         "sacrifice-optical"),
    )
    for name, path, env_name, identity_name in media:
        if not path.is_file():
            checks.append(Check(
                name, WARN, f"not found: {path}",
                f"stage media you own at {path}, or set ${env_name}; provenance and measured "
                "identities: docs/planning/newsheep/ASSETS-AND-TOOLING.md",
                scope=scope))
            continue
        detail = f"{path} ({path.stat().st_size} bytes)"
        default_path, expected_size, expected_sha = _rage128ps.MEDIA_IDENTITIES[identity_name]
        if path == default_path and path.stat().st_size != expected_size:
            checks.append(Check(
                name, WARN, detail + f"; measured default size is {expected_size}",
                "verify this media against docs/planning/newsheep/ASSETS-AND-TOOLING.md",
                scope=scope))
        elif deep and path == default_path:
            actual = _rage128ps.sha256(path)
            status = OK if actual == expected_sha else WARN
            checks.append(Check(
                name, status, detail + f"; sha256 {actual}",
                "verify this media against docs/planning/newsheep/ASSETS-AND-TOOLING.md"
                if status == WARN else "", scope=scope))
        else:
            checks.append(Check(name, OK, detail, scope=scope))

    command = _rage128ps.recovery_command(disk, ndrv)
    if ndrv.is_file():
        actual = _rage128ps.sha256(ndrv)
        if actual == _rage128ps.NDRV_SHA256:
            checks.append(Check(
                "ati-rage128ps-ndrv", OK,
                f"{ndrv}; sha256 {actual}", scope=scope))
        else:
            checks.append(Check(
                "ati-rage128ps-ndrv", WARN,
                f"wrong file at {ndrv}; sha256 {actual}; it will not be overwritten",
                f"move the wrong file aside, then run: {command}", scope=scope))
    elif disk.is_file():
        try:
            _rage128ps.carved_ndrv(disk, ndrv)
        except _rage128ps.NdrvRecoveryError as exc:
            checks.append(Check("ati-rage128ps-ndrv", WARN, str(exc), command, scope=scope))
        else:
            checks.append(Check(
                "ati-rage128ps-ndrv", WARN,
                f"absent at {ndrv}; RECOVERABLE from the configured games disk and the census "
                "will stage it atomically on demand",
                command, scope=scope))
    else:
        checks.append(Check(
            "ati-rage128ps-ndrv", WARN,
            f"absent at {ndrv}; games disk is also absent, so auto-extraction cannot run; "
            f"expected sha256 {_rage128ps.NDRV_SHA256}; permanent location "
            f"{_rage128ps.DEFAULT_NDRV}", command, scope=scope))
    return checks


def _stale_configure_input(makefile: Path, unix_dir: Path) -> Path | None:
    """The first tracked configure input strictly newer than the generated Makefile, else None.

    WHY: `src/Unix/Makefile.in` has a guard rule (#1197), `Makefile: Makefile.in configure.ac
    $(wildcard m4/*.m4)`, that FATALs when any of those is newer than the configured Makefile --
    but only once `make build-ss` runs, which a gate reaches after waiting on the host lock
    (2026-11-12: ~9 min wasted). This mirrors that rule exactly (same inputs, same strict
    mtime comparison, same remedy) so doctor can say so up front. It does not look at
    config.status/config.h: the build does not either, so a looser or stricter rule here would
    disagree with what `make` will actually enforce. Absent inputs are skipped, never an error.
    """
    # Whole seconds, on purpose. The make that runs this rule on macOS is /usr/bin/make 3.81,
    # which compares mtimes at one-second resolution (measured 2026-11-12: an input 0.999999999 s
    # newer is "up to date", 1 s newer is stale). Comparing finer than that would call a tree
    # stale that make accepts. The cost is the reverse case: a newer make with sub-second
    # comparison could FATAL on a tree this check passes; make's own guard still catches that.
    def whole_seconds(p: Path) -> int:
        return p.stat().st_mtime_ns // 1_000_000_000

    try:
        built = whole_seconds(makefile)
    except OSError:
        return None
    inputs = [unix_dir / "Makefile.in", unix_dir / "configure.ac", *sorted((unix_dir / "m4").glob("*.m4"))]
    for path in inputs:
        try:
            if whole_seconds(path) > built:
                return path
        except OSError:
            continue
    return None


def check_configured(binary: Path | None = None, unix_dir: Path | None = None) -> Check:
    """Has the one-time ./configure been run? (`make build-ss` FAILS on an unconfigured tree.)

    Accepts EITHER marker: the generated `src/Unix/Makefile` (what `sheep doctor` looked for) or
    the `config.status` next to the binary (what the retired `e2e/doctor.py` looked for). Both are
    written by the same configure run, so this cannot report "configured" for a tree either tool
    previously called unconfigured.
    """
    binary = Path(binary) if binary else DEFAULT_BINARY
    unix_dir = Path(unix_dir) if unix_dir else UNIX_DIR
    stale = _stale_configure_input(unix_dir / "Makefile", unix_dir)
    if stale:
        # The remedy below carries the canonical flags from GETTING-STARTED. A tree configured with other
        # flags (--with-sdl2, ...) would silently change shape if that were pasted as is, so the
        # detail points at config.status, which a stale tree still has and which records them.
        return Check("configured", FAIL,
                     f"{stale.name} is newer than the configured src/Unix/Makefile -- "
                     "configuration is stale (make build-ss will stop with FATAL, #1197). "
                     "If you configured with your own flags, reuse them: "
                     "`src/Unix/config.status --config` prints them",
                     CONFIGURE_REMEDY.replace("NO_CONFIGURE=1", "rm -rf obj && NO_CONFIGURE=1", 1),
                     scope=SCOPE_BUILD)
    markers = [unix_dir / "Makefile", binary.resolve().parent / "config.status"]
    found = [m for m in markers if m.exists()]
    if found:
        return Check("configured", OK, f"{found[0].name} present", scope=SCOPE_BUILD)
    return Check("configured", FAIL,
                 "src/Unix/Makefile missing — tree is not configured", CONFIGURE_REMEDY,
                 scope=SCOPE_BUILD)


def _makefile_var(makefile: Path, name: str) -> str:
    for line in makefile.read_text(errors="replace").splitlines():
        key, sep, value = line.partition("=")
        if sep and key.strip() == name:
            return value.strip()
    return ""


def _first_shell_word(value: str) -> str | None:
    if not value:
        return None
    try:
        words = shlex.split(value)
    except ValueError:
        words = value.split()
    return words[0] if words else None


def check_compile_cache(makefile: Path | None = None) -> Check:
    """Does this checkout compile through the shared, cross-worktree ccache (tools/ns-ccache)?

    WHY: every agent works in a fresh worktree, and a cold emulator build took 50-200 s on a quiet
    host and ~1050 s on a loaded one (2026-09-26). Plain `CC="ccache gcc"` does not share objects
    between worktrees, because the build uses -g and ccache then hashes the compile directory;
    `ns-ccache` sets base_dir/hash_dir so they do. WARN only: an uncached build is slow, not wrong.
    It reads the configured Makefile, so it describes what `make` WILL run, not the environment.
    """
    makefile = Path(makefile) if makefile else UNIX_DIR / "Makefile"
    remedy = ("reconfigure with the shared cache: " + CONFIGURE_REMEDY +
              "; then check `ccache -s` after a build (docs/GETTING-STARTED.md#configure-and-build)")
    if not makefile.exists():
        return Check("compile-cache", WARN, "tree not configured; cannot tell which compiler it uses",
                     remedy, scope=SCOPE_BUILD)
    cc, cxx = _makefile_var(makefile, "CC"), _makefile_var(makefile, "CXX")
    have_ccache = shutil.which("ccache") is not None
    if not have_ccache:
        return Check("compile-cache", WARN,
                     f"ccache is not installed (CC = {cc or '?'}); every build of a fresh worktree is cold",
                     "brew install ccache, then " + remedy, scope=SCOPE_BUILD)
    launchers = [word for word in (_first_shell_word(cc), _first_shell_word(cxx)) if word]
    if launchers and all(Path(word).name == "ns-ccache" for word in launchers):
        foreign = [w for w in launchers if Path(w).resolve() != NS_CCACHE.resolve()]
        if foreign:
            return Check("compile-cache", WARN,
                         f"CC/CXX use another checkout's launcher ({foreign[0]}): its base_dir is "
                         "that checkout, so paths here are not rewritten and objects may miss",
                         remedy, scope=SCOPE_BUILD)
        try:
            cache_dir = subprocess.run(["ccache", "-k", "cache_dir"], capture_output=True,
                                       text=True, timeout=10).stdout.strip()
        except (OSError, subprocess.SubprocessError):
            cache_dir = ""
        return Check("compile-cache", OK,
                     f"CC/CXX via tools/ns-ccache: shared cache {cache_dir or '(ccache default)'}, "
                     "base_dir = this checkout, hash_dir off", scope=SCOPE_BUILD)
    if "ccache" in cc or "ccache" in cxx:
        return Check("compile-cache", WARN,
                     f"plain ccache (CC = {cc}): with -g it hashes this checkout's directory, so "
                     "objects are NOT shared with other worktrees", remedy, scope=SCOPE_BUILD)
    return Check("compile-cache", WARN, f"compiler is not cached (CC = {cc or '?'})", remedy,
                 scope=SCOPE_BUILD)


def check_rust_compile_cache() -> Check:
    """Is `sccache` on PATH for SheepStation Cargo builds (SheepStation/tools/with-sccache.sh)?

    Advisory WARN only: `with-sccache.sh` falls back transparently to uncached builds when
    `sccache` is absent, so a missing binary slows down Rust builds rather than breaking them.
    """
    remedy = ("brew install sccache (optional; SheepStation/tools/with-sccache.sh uses it "
              "automatically when on PATH; check `sccache --show-stats` after a build — "
              "docs/GETTING-STARTED.md#configure-and-build)")
    sccache_path = shutil.which("sccache")
    if not sccache_path:
        return Check(
            "rust-compile-cache", WARN,
            "sccache is not on PATH; SheepStation Cargo builds will compile uncached",
            remedy, scope=SCOPE_BUILD)
    return Check(
        "rust-compile-cache", OK,
        f"sccache on PATH ({sccache_path}); used by SheepStation/tools/with-sccache.sh",
        scope=SCOPE_BUILD)


def aqua_session_name() -> str | None:
    """`launchctl managername`, or None when it cannot be asked (not macOS).

    The primitive under `check_gui_session()`. `sse2e.runner.gui_session_ok()` also builds on it,
    so the run-time gate and the doctors read one measurement -- while keeping runner's
    deliberately CONSERVATIVE rule (uncertainty must never block a legitimate run).
    """
    try:
        proc = subprocess.run(["launchctl", "managername"],
                              capture_output=True, text=True, timeout=5)
    except (FileNotFoundError, OSError, subprocess.SubprocessError):
        return None
    return proc.stdout.strip()


def check_gui_session() -> Check:
    """HEAVY has no headless path; it needs a logged-in Aqua session.

    Never FAILs: the measurement is conservative (see `aqua_session_name`), and both front ends
    treat this as informational rather than as a readiness blocker.
    """
    name = aqua_session_name()
    if name is None:
        return Check("gui-session", WARN,
                     "launchctl not available (not macOS) — cannot check session type",
                     "nothing to fix if you only build and run offline tests; booting a guest "
                     "needs macOS with a logged-in GUI session")
    if name == "Aqua":
        return Check("gui-session", OK, "Aqua session present (the SDL window can open)")
    return Check(
        "gui-session", WARN, f"not an Aqua session (launchctl managername = {name!r})",
        "HEAVY/9.2.1 boots and `make e2e` need a logged-in GUI session — there is no Xvfb "
        "equivalent on macOS")


def check_dylibs(binary: Path | None = None) -> list[Check]:
    """The Homebrew libraries: which ones are LINKED, and are the linked ones still on disk?

    Two distinct facts, from one `otool -L` parse:

      * `lib:<name>` (WARN when absent) -- degraded, not fatal.
      * `dylibs-present` (FAIL when a linked dylib is gone) -- a linked-but-missing dylib means
        the binary cannot exec at all, so no boot of any kind can succeed.
    """
    binary = Path(binary) if binary else DEFAULT_BINARY
    if not binary.exists():
        return [Check("dylibs", WARN,
                      "binary not built — cannot check linked libs (needs sdl3 / vde)",
                      "build the binary first, then re-run", scope=SCOPE_BUILD)]
    try:
        proc = subprocess.run(["otool", "-L", str(binary)], capture_output=True, text=True)
    except (FileNotFoundError, OSError):
        # otool is macOS-only; upstream rcarmo/macemu-jit targets Linux ARM64 and
        # docs/UPSTREAM-LINEAGE-SYNC.md keeps that backlog alive, so neither doctor may crash there.
        return [Check("dylibs", WARN, "otool not available (not macOS) — cannot check linked libs",
                      "install the Xcode command-line tools (`xcode-select --install`) to "
                      "provide otool, or ignore on non-macOS hosts", scope=SCOPE_BUILD)]
    if proc.returncode != 0:
        return [Check("dylibs", WARN, "otool failed",
                      f"run `otool -L {binary}` to see why; rebuild with `make build` if the "
                      "binary is damaged", scope=SCOPE_BUILD)]

    linked = proc.stdout
    out: list[Check] = []
    for lib, brew, why in DYLIBS:
        if lib.lower() in linked.lower():
            out.append(Check(f"lib:{lib}", OK, why, scope=SCOPE_BUILD))
        else:
            out.append(Check(f"lib:{lib}", WARN, f"not linked — {why} unavailable",
                             f"brew install {brew}, then re-run ./configure and `make build`",
                             scope=SCOPE_BUILD))

    missing = [ln.split()[0] for ln in linked.splitlines()
               if "/opt/homebrew" in ln and not Path(ln.split()[0]).exists()]
    if missing:
        out.append(Check("dylibs-present", FAIL,
                         f"linked but missing from disk: {', '.join(missing)}",
                         "`brew install sdl3 vde` (the binary cannot start without "
                         "the dylibs it links)", scope=SCOPE_BUILD))
    else:
        out.append(Check("dylibs-present", OK, "every linked Homebrew dylib is on disk",
                         scope=SCOPE_BUILD))
    return out


_SHEEPSSL_CAPABILITY_MARKER = b"NewSheep-Engine-Capability/sheepssl/2\0"
_SHEEPSSL_AUTO_ON_MARKER = b"NewSheep-Engine-SheepSSL-Auto/on\0"
_SHEEPSSL_AUTO_OFF_MARKER = b"NewSheep-Engine-SheepSSL-Auto/off\0"
_SHEEPSSL_SIMPLIFY_CAPABILITY_MARKER = b"NewSheep-Engine-Capability/sheepssl-simplify/1\0"
_SHEEPSSL_SIMPLIFY_AUTO_ON_MARKER = b"NewSheep-Engine-SheepSSL-Simplify-Auto/on\0"
_SHEEPSSL_SIMPLIFY_AUTO_OFF_MARKER = b"NewSheep-Engine-SheepSSL-Simplify-Auto/off\0"


def check_sheepssl(binary: Path | None = None, *, state_dir: Path | None = None) -> Check:
    """Informational SheepSSL status: build flag, Automatic default, and CA path (#3757).

    Always returns `OK` because README default developer builds configure without
    `--with-sheepssl` and the per-host CA is generated on the first bridged boot.
    """
    binary = Path(binary) if binary else DEFAULT_BINARY
    env_dir = os.environ.get("NS_SHEEPSSL_DIR", "").strip()
    if state_dir is not None:
        ca_dir = Path(state_dir)
    elif env_dir:
        ca_dir = Path(env_dir)
    else:
        # Match SheepShaver/SheepStation's user_home_dir() lookup instead of $HOME.
        ca_dir = Path(pwd.getpwuid(os.getuid()).pw_dir) / "Library" / "Application Support" / "SheepStation" / "sheepssl"
    ca_path = ca_dir / "sheepssl-ca.der"
    ca_state = f"CA {'present' if ca_path.is_file() else 'absent'} at {ca_path}"

    if not binary.is_file():
        return Check("sheepssl", OK, f"binary not built (--with-sheepssl enables bridge); {ca_state}",
                     scope=SCOPE_BUILD)
    data = binary.read_bytes()
    if _SHEEPSSL_CAPABILITY_MARKER not in data:
        return Check("sheepssl", OK, f"not built (--without-sheepssl); {ca_state}", scope=SCOPE_BUILD)
    auto_on = _SHEEPSSL_AUTO_ON_MARKER in data
    auto_off = _SHEEPSSL_AUTO_OFF_MARKER in data
    default_state = "on" if auto_on and not auto_off else ("off" if auto_off and not auto_on else "unknown")
    # #47: the HTML simplifier's Automatic default, or `absent` for an engine that predates the
    # `sheepssl_simplify` pref (the app then greys "Simplify modern web pages").
    if _SHEEPSSL_SIMPLIFY_CAPABILITY_MARKER not in data:
        simplify = "absent"
    else:
        s_on = _SHEEPSSL_SIMPLIFY_AUTO_ON_MARKER in data
        s_off = _SHEEPSSL_SIMPLIFY_AUTO_OFF_MARKER in data
        simplify = "on" if s_on and not s_off else ("off" if s_off and not s_on else "unknown")
    return Check("sheepssl", OK,
                 f"built (--with-sheepssl, default={default_state}, simplify={simplify}); {ca_state}",
                 scope=SCOPE_BUILD)
