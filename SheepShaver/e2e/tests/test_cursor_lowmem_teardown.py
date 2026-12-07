"""Source contract for the #988 cursor probe's authentic-shutdown path."""

from pathlib import Path


SOURCE = (Path(__file__).resolve().parents[2] / "src/Unix/main_unix.cpp").read_text()
QUIT = SOURCE[SOURCE.index("static void Quit(void)"):
              SOURCE.index("/*\n *  Initialize Kernel Data segments", SOURCE.index("static void Quit(void)"))]


def test_cursor_probe_reports_and_disarms_before_guest_memory_teardown():
    report = QUIT.index("ns_m18_cursor_lowmem_report();")
    disarm = QUIT.index("ns_cursor_lowmem_trace = false;", report)
    cpu_exit = QUIT.index("exit_emul_ppc();")
    memory_gone = QUIT.index("ns_m18_mark_guest_mem_gone();")
    exit_all = QUIT.index("ExitAll();")
    ram_release = QUIT.index("vm_mac_release(RAMBase, RAMSize);")

    assert report < disarm < cpu_exit
    assert memory_gone < exit_all < ram_release
