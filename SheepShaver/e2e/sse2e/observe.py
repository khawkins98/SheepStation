"""Parse deterministic lifecycle signals from SheepShaver stderr."""
from __future__ import annotations

import re
from dataclasses import dataclass

_BOOT_RE = re.compile(
    # The win=/title= fields (added 2026-06-05) sit between modal= and ticks=; tolerate them.
    r"\[BOOT\] idle frontApp='(?P<app>[^']*)' modal=(?P<modal>\d+).*? ticks=\d+ \((?P<secs>[\d.]+)s\)"
)
# The clean-exit signature: "Shutdown complete." plus the atexit session block.
# NOTE: the atexit line is emitted by the JIT, so saw_clean_shutdown is coupled to JIT mode. The
# harness always runs the JIT (default), so both signatures appear; but a deliberate NS_USE_JIT=0
# run would report a genuine clean shutdown as "unclean". Loosen this if a no-JIT mode is ever tested.
_SHUTDOWN_RE = re.compile(r"Shutdown complete\.")
_ATEXIT_RE = re.compile(r"PPC-JIT-A64: session ")

# A guest CPU fault the emulator dumped. The JIT SIGSEGV handler emits a bare signal line
# followed by the fault pc/ea (sheepshaver_glue.cpp: "SIGSEGV\n  pc %p\n  ea %p\n"). Anchor on
# that two-line shape so the token merely appearing in prose can't false-positive.
_GUEST_CRASH_RE = re.compile(r"^SIG(?:SEGV|BUS|ILL)\n\s+pc 0x", re.MULTILINE)
_GUEST_CRASH_EA_RE = re.compile(
    r"^SIG(?:SEGV|BUS|ILL)\n\s+pc 0x[0-9a-fA-F]+\n\s+ea (0x[0-9a-fA-F]+)", re.MULTILINE)
_GUEST_CRASH_OWNER_RE = re.compile(r"jit-owner guest=(0x[0-9a-fA-F]+)")
# #1884: the SIGSEGV handler names a fatal fault that IS the interpreter's flat fetch of the
# guest PC (sheepshaver_glue.cpp, guest_fetch_fault.h). It is printed IN ADDITION to the
# generic "SIGSEGV" block, so saw_guest_crash() is unchanged; this only attributes the crash.
# It says the guest PC had no readable host page. It does NOT say the guest had no
# translation for it: vm_shadow=1 means guest VM was live and the flat fetch may have ignored
# a valid guest mapping (#1621/#1760), so a consumer must keep that field with the verdict.
_GUEST_FETCH_FAULT_RE = re.compile(
    r"^\[GUEST-FETCH-FAULT\] FATAL interpreter instruction fetch of guest "
    r"pc=(?P<pc>0x[0-9a-fA-F]{8}) hit an unreadable host page: region=(?P<region>\S+) "
    r"lr=(?P<lr>0x[0-9a-fA-F]{8}) ctr=(?P<ctr>0x[0-9a-fA-F]{8}) msr=(?P<msr>0x[0-9a-fA-F]{8}) "
    r"vm_shadow=(?P<vm_shadow>[01]) ",
    re.MULTILINE)


@dataclass(frozen=True)
class BootReady:
    front_app: str
    modal: bool
    secs: float


def parse_boot_ready(line: str) -> BootReady | None:
    """Return a BootReady if the line is the [BOOT] idle signal, else None."""
    m = _BOOT_RE.search(line)
    if not m:
        return None
    return BootReady(
        front_app=m.group("app"),
        modal=m.group("modal") != "0",
        secs=float(m.group("secs")),
    )


def is_desktop_ready(ev: BootReady) -> bool:
    """True only when idle at the Finder desktop (not blocked on a modal dialog)."""
    return ev.front_app == "Finder" and not ev.modal


_FRONTAPP_RE = re.compile(r"frontApp='(?P<app>[^']*)'")


def front_app(line: str) -> str | None:
    """The frontmost-app name from a [BOOT]/[APP] line, else None.

    The emulator emits `[APP] frontApp='X'` whenever the frontmost app changes, so the harness can
    wait for a specific app (e.g. Speedometer auto-launching) deterministically, not by timing.
    """
    m = _FRONTAPP_RE.search(line)
    return m.group("app") if m else None


_APP_RE = re.compile(
    r"\[APP\] frontApp='(?P<app>[^']*)' modal=(?P<modal>\d+)"
    r"(?: win=(?P<win>0x[0-9a-fA-F]+))?(?: title='(?P<title>[^']*)')? ticks=(?P<ticks>\d+)"
)


@dataclass(frozen=True)
class AppEvent:
    app: str
    modal: bool
    win: str      # front-window pointer, e.g. "0x12ab34" ("" if none)
    title: str    # front-window title ("" if untitled / unavailable)
    ticks: int    # guest Ticks (60/s) — for timing instrumentation


def parse_app(line: str) -> AppEvent | None:
    """Parse an `[APP]` signal line into its fields (app/modal/win/title/ticks), else None.

    `win` (the front-window address) changes whenever one dialog replaces another even if the app
    and modal flag are unchanged — the primitive for gating each benchmark drive-step on the actual
    window transition instead of a fixed sleep.
    """
    m = _APP_RE.search(line)
    if not m:
        return None
    return AppEvent(
        app=m.group("app"),
        modal=m.group("modal") != "0",
        win=m.group("win") or "",
        title=m.group("title") or "",
        ticks=int(m.group("ticks")),
    )


_READY_RE = re.compile(r"\[READY\] desktop settled")
_READY_DETAIL_RE = re.compile(
    r"\[READY\] desktop settled frontApp='(?P<app>[^']*)'.*?modal=(?P<modal>\d+)"
    r".*?ticks=(?P<ticks>\d+) \((?P<secs>[\d.]+)s\)"
)


@dataclass(frozen=True)
class DesktopReady:
    front_app: str
    modal: bool
    ticks: int
    secs: float


def parse_desktop_ready(line: str) -> DesktopReady | None:
    """Parse the detailed settled-Finder signal, including guest timing."""
    m = _READY_DETAIL_RE.search(line)
    if not m:
        return None
    return DesktopReady(
        front_app=m.group("app"),
        modal=m.group("modal") != "0",
        ticks=int(m.group("ticks")),
        secs=float(m.group("secs")),
    )


def saw_desktop_ready(text: str) -> bool:
    """True if the emulator emitted the settled-desktop `[READY]` signal — the Finder has been
    frontmost and non-modal for a ~2 s dwell. A more robust "desktop actually usable" marker than the
    first `[BOOT] idle`, which can fire before the Finder finishes drawing the desktop.
    """
    return bool(_READY_RE.search(text))


def saw_clean_shutdown(text: str) -> bool:
    """True if the log shows a clean guest shutdown (both signatures present)."""
    return bool(_SHUTDOWN_RE.search(text)) and bool(_ATEXIT_RE.search(text))


def saw_guest_crash(text: str) -> bool:
    """True if the emulator dumped a guest CPU fault (SIGSEGV/SIGBUS/SIGILL).

    A crash during shutdown must never be scored as a clean OR a "no Shut Down dialog"
    outcome: the atexit XPRAM save still runs and the process still exits non-zero, so a
    classifier keying only on positive-shutdown strings silently absorbs a segfault into the
    generic-lifecycle-failure bucket. This exact confusion masked the #1126 v02.13 crashes as
    "NODIALOG" until a boot.log audit found the SIGSEGV. Detect it positively so the verdict
    can name it a crash, distinct from a genuine no-dialog / timeout."""
    return bool(_GUEST_CRASH_RE.search(text))


def guest_fetch_fault(text: str) -> dict[str, object] | None:
    """The first #1884 named guest-fetch fatal, or None.

    None means the line is absent: either no crash, or a crash that is not the interpreter's
    fetch of the PC (a data fault, a JIT-code fault, or a predecode that ran past the block's
    first word, none of which the emulator attributes). On a binary that predates the line it
    is not evidence that no wild branch happened."""
    m = _GUEST_FETCH_FAULT_RE.search(text)
    if not m:
        return None
    return {
        "pc": m.group("pc"),
        "region": m.group("region"),
        "lr": m.group("lr"),
        "ctr": m.group("ctr"),
        "msr": m.group("msr"),
        "vm_shadow": m.group("vm_shadow") == "1",
    }


def guest_crash_summary(text: str) -> str | None:
    """A short, actionable one-line summary of the first guest crash, or None if there is none."""
    if not _GUEST_CRASH_RE.search(text):
        return None
    parts = ["SIGSEGV"]
    ea = _GUEST_CRASH_EA_RE.search(text)
    if ea:
        parts.append(f"ea={ea.group(1)}")
    owner = _GUEST_CRASH_OWNER_RE.search(text)
    if owner:
        parts.append(f"jit-owner guest={owner.group(1)}")
    fetch = guest_fetch_fault(text)
    if fetch:
        parts.append(
            f"guest-fetch-fault pc={fetch['pc']} region={fetch['region']} "
            f"lr={fetch['lr']} vm_shadow={1 if fetch['vm_shadow'] else 0}")
    return " ".join(parts)
