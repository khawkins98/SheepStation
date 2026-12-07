from pathlib import Path

from sse2e import observe

FIX = Path(__file__).parent / "fixtures"


def test_parse_boot_ready_finder():
    line = "[BOOT] idle frontApp='Finder' modal=0 ticks=812 (13.5s)"
    ev = observe.parse_boot_ready(line)
    assert ev == observe.BootReady(front_app="Finder", modal=False, secs=13.5)


def test_parse_boot_ready_ignores_non_matching():
    assert observe.parse_boot_ready("[HB 14s] blocks=620M") is None


def test_boot_ready_blocked_on_dialog():
    line = "[BOOT] idle frontApp='' modal=1 ticks=300 (5.0s)"
    ev = observe.parse_boot_ready(line)
    assert ev is not None
    assert observe.is_desktop_ready(ev) is False


def test_boot_ready_desktop_ok():
    ev = observe.BootReady(front_app="Finder", modal=False, secs=13.5)
    assert observe.is_desktop_ready(ev) is True


# A guest SIGSEGV block exactly as the JIT dumper emits it (sheepshaver_glue.cpp:11372), followed
# by the atexit teardown context that ALSO appears on a crashing run. This is the #1126 confound:
# the process still runs its atexit XPRAM save and exits, so a clean-shutdown check is not enough --
# a crash must be detected positively, or it gets bucketed as a benign "no Shut Down dialog".
_CRASH_LOG = (
    "[BOOT] host shutdown requested — ADB Power key down\n"
    "[BOOT] Power key up; waiting for Shut Down dialog\n"
    "SIGSEGV\n"
    "  pc 0x132629c4c\n"
    "  ea 0x440043fa0072\n"
    "  a64-insn 0xb8604a61\n"
    "  jit-owner guest=0x68097880 insns=2 native=+0x2c/0x64\n"
    "[NVRAM] XPRAM persisted at process teardown (PRAM settings preserved)\n"
    "[DUMP-DONE] atexit dumps complete\n"
)


def test_guest_crash_detected():
    assert observe.saw_guest_crash(_CRASH_LOG) is True


def test_guest_crash_is_not_a_clean_shutdown():
    # The exact #1126 masking: a crash log with an atexit line but no "Shutdown complete."
    # must read as crash=True AND clean=False, never conflated.
    assert observe.saw_guest_crash(_CRASH_LOG) is True
    assert observe.saw_clean_shutdown(_CRASH_LOG) is False


def test_guest_crash_summary_is_actionable():
    summary = observe.guest_crash_summary(_CRASH_LOG)
    assert summary is not None
    assert "SIGSEGV" in summary
    assert "ea=0x440043fa0072" in summary
    assert "guest=0x68097880" in summary


# #1884: the #1882 wild-branch shape as the emulator now prints it -- the generic block is
# unchanged and the named line is added after the host-image lines.
_WILD_FETCH_LOG = (
    "[JIT 72.49s] first compile in 64KB region 29190000 (pc=291928f8)\n"
    "SIGSEGV\n"
    "  pc 0x100c32948\n"
    "  ea 0x4000291928f8\n"
    "  host-sym _ZL16vm_read_memory_4y (nearest visible symbol; offset unavailable; confirm with atos)\n"
    "[GUEST-FETCH-FAULT] FATAL interpreter instruction fetch of guest pc=0x291928f8 "
    "hit an unreadable host page: region=outside-RAM-DRcache-arena lr=0x291928f8 "
    "ctr=0x00000000 msr=0x0000d032 vm_shadow=0 ram=[0x00000000,+0x10000000) "
    "(guest control transfer to a PC the flat fetch cannot read; exit stays 70)\n"
)


def test_guest_fetch_fault_is_attributed():
    assert observe.saw_guest_crash(_WILD_FETCH_LOG) is True   # generic detector unchanged
    fetch = observe.guest_fetch_fault(_WILD_FETCH_LOG)
    assert fetch == {
        "pc": "0x291928f8", "region": "outside-RAM-DRcache-arena", "lr": "0x291928f8",
        "ctr": "0x00000000", "msr": "0x0000d032", "vm_shadow": False,
    }
    summary = observe.guest_crash_summary(_WILD_FETCH_LOG)
    assert summary is not None
    assert "ea=0x4000291928f8" in summary
    assert "guest-fetch-fault pc=0x291928f8" in summary
    assert "vm_shadow=0" in summary


def test_guest_fetch_fault_absent_on_a_data_fault():
    # A JIT data fault is not attributed: no named line, so no fetch verdict.
    assert observe.guest_fetch_fault(_CRASH_LOG) is None
    assert "guest-fetch-fault" not in (observe.guest_crash_summary(_CRASH_LOG) or "")


def test_guest_fetch_fault_keeps_vm_shadow():
    # vm_shadow=1 must survive parsing: on a VM-on run the flat fetch may have ignored a valid
    # guest mapping, so the verdict is not "guest wild branch" without that field.
    text = _WILD_FETCH_LOG.replace("vm_shadow=0", "vm_shadow=1")
    fetch = observe.guest_fetch_fault(text)
    assert fetch is not None and fetch["vm_shadow"] is True


def test_guest_crash_absent_in_clean_log():
    text = (FIX / "clean_boot_shutdown.log").read_text()
    assert observe.saw_guest_crash(text) is False
    assert observe.guest_crash_summary(text) is None


def test_guest_crash_not_triggered_by_prose_mention():
    # The token appearing in narrative log text must not false-positive; the detector anchors
    # on the two-line "SIGSEGV\n  pc 0x..." dump shape.
    prose = "[EXIT] a SIGSEGV handler was installed; check if SIGSEGV works for all registers\n"
    assert observe.saw_guest_crash(prose) is False


def test_clean_exit_detected_in_log():
    text = (FIX / "clean_boot_shutdown.log").read_text()
    assert observe.saw_clean_shutdown(text) is True


def test_clean_exit_absent_when_only_boot():
    text = (FIX / "boot_ready.log").read_text()
    assert observe.saw_clean_shutdown(text) is False


def test_saw_desktop_ready():
    assert observe.saw_desktop_ready(
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=489 (8.2s)") is True
    assert observe.saw_desktop_ready("[BOOT] idle frontApp='Finder' modal=0 ticks=300 (5.0s)") is False


def test_parse_desktop_ready_with_guest_timing():
    ev = observe.parse_desktop_ready(
        "[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=3022 (50.4s)"
    )
    assert ev == observe.DesktopReady(front_app="Finder", modal=False, ticks=3022, secs=50.4)


def test_parse_app_full_signal():
    ev = observe.parse_app(
        "[APP] frontApp='Speedometer 4.02' modal=1 win=0x1edcf8c0 title='All Done!' ticks=5245"
    )
    assert ev is not None
    assert ev.app == "Speedometer 4.02" and ev.modal is True
    assert ev.win == "0x1edcf8c0" and ev.title == "All Done!" and ev.ticks == 5245


def test_parse_app_empty_title_nonmodal():
    ev = observe.parse_app("[APP] frontApp='Finder' modal=0 win=0x10b24110 title='Desktop' ticks=369")
    assert ev is not None and ev.app == "Finder" and ev.modal is False and ev.title == "Desktop"


def test_parse_app_back_compat_no_win_title():
    # Older signal form (no win=/title=) must still parse.
    ev = observe.parse_app("[APP] frontApp='Finder' modal=0 ticks=900")
    assert ev is not None and ev.app == "Finder" and ev.win == "" and ev.title == "" and ev.ticks == 900


def test_parse_app_ignores_boot_line():
    assert observe.parse_app("[BOOT] idle frontApp='Finder' modal=0 ticks=369 (6.2s)") is None


def test_parse_boot_ready_tolerates_win_title_fields():
    line = "[BOOT] idle frontApp='Finder' modal=0 win=0x10b24110 title='Desktop' ticks=369 (6.2s)"
    ev = observe.parse_boot_ready(line)
    assert ev is not None and ev.front_app == "Finder" and ev.modal is False and ev.secs == 6.2


def test_parse_app_apostrophe_is_sanitized_not_raw():
    # The emulator replaces a literal "'" with "`" before emitting (emul_op.cpp e2e_log_safe_char),
    # so single-quoted fields stay parseable. A title with a backtick parses cleanly...
    ev = observe.parse_app("[APP] frontApp='Finder' modal=0 win=0x1 title='It`s done' ticks=42")
    assert ev is not None and ev.title == "It`s done"
    # ...and a RAW apostrophe (the bug guarded against) would truncate the title at the quote —
    # documenting why the C++ sanitizer must run.
    ev2 = observe.parse_app("[APP] frontApp='Finder' modal=0 win=0x1 title='It's done' ticks=42")
    assert ev2 is None or ev2.title != "It's done"
