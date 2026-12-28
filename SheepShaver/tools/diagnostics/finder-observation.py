"""Non-scoring paired input experiment for #289. See FINDER-SELECTION-SPIKE.md.

All local frames, application logs and JSON are private guest evidence.
The caller supplies an installed system and, for paired trials, the experimental MacBinary.
"""

import argparse
from dataclasses import asdict
import json
import os
from pathlib import Path
import secrets
import subprocess
import tempfile
import time

import apm
from sse2e import finder, guards, inspect_ui, menus, waits
from sse2e.driver import UiDriver
from sse2e.session import GuestSession


def fixture(work, agent):
    # hfsutils uses a per-HOME volume registry. Never touch the host's default.
    def run(*args):
        subprocess.run(args, check=True, env=dict(os.environ, HOME=str(work)))

    disc = work / "fixture.img"
    disc.write_bytes(bytes(8 * 1024 * 1024))
    run("hformat", "-l", "Zprobe", str(disc))
    if agent is not None:
        run("hcopy", "-m", str(agent), ":ProbeAgent")
    for folder in ("Alpha", "Alpine", "Beta"):
        run("hmkdir", ":" + folder)
        run("hmkdir", ":" + folder + ":Twin")
    run("humount")
    disc.write_bytes(apm.wrap_hfs_data_only(disc.read_bytes(), name=b"Zprobe"))
    return disc


def observe(session, work, args):
    session.start()
    deadline = time.monotonic() + 150
    while "[READY] desktop settled" not in session.log_text():
        session.verify()
        if time.monotonic() >= deadline:
            raise TimeoutError("desktop")
        time.sleep(0.5)
    rpc = session.attach_rpc()
    rec = inspect_ui.inspect_rpc(
        rpc, out=work / "absent.png", foreground=True, selection=True
    )
    (work / "absent.json").write_text(json.dumps(rec))
    console = session.attach_console()
    driver = UiDriver(
        session=session,
        console=console,
        snapshot_transport=session.snapshot_transport,
        dump_dir=session.dump_dir,
        artifacts_dir=work,
    )

    def sample(label):
        rec = inspect_ui.inspect_rpc(rpc, foreground=True)
        (work / (label + ".json")).write_text(json.dumps(rec))
        console.capture(str(work / (label + ".png")))
        return rec

    def log(**row):
        with (work / "observations.jsonl").open("a") as out:
            print(json.dumps(row), file=out)
        print(row["label"])

    def read(label):
        rec = sample(label)
        log(
            label=label,
            front=rec["front_window"],
            selection=asdict(rpc.guest_agent_get_finder_selection()),
        )

    def pairs(context, key):
        delay = None
        for i in range(args.pairs):
            for query in (True, False) if i % 2 == 0 else (False, True):
                label = f"{context}-{i}-{query}"
                if context == "dialog":
                    console.key("super-a")
                    console.key("b")
                    console.key("super-a")
                    time.sleep(0.5)
                before = sample(label + "-before")
                expected = "Finder" if context == "finder" else "SimpleText"
                front = before["front_window"]
                if (
                    before["front_app"] != expected
                    or not front
                    or not front["active"]
                    or (context == "finder" and front["title"] != "Zprobe")
                    or (front["isDialog"] != (context == "dialog"))
                ):
                    raise RuntimeError(f"unexpected recipient before {label}")
                offset = len(session.log_text())
                start = time.monotonic()
                if query:
                    selection = asdict(rpc.guest_agent_get_finder_selection())
                else:
                    time.sleep(delay)
                    selection = None
                sent = time.monotonic()
                console.key(key)
                time.sleep(0.6)
                after = sample(label + "-after")
                log(
                    label=label,
                    elapsed=sent - start,
                    input_at=sent,
                    key=key,
                    selection=selection,
                    before=front,
                    after=after["front_window"],
                    app=after["front_app"],
                    transitions=[
                        ln
                        for ln in session.log_text()[offset:].splitlines()
                        if "[APP]" in ln
                    ],
                )
                if query:
                    delay = sent - start
                if after["front_app"] != expected or after["front_window"] != front:
                    raise RuntimeError(f"focus changed during {label}")
                if context != "dialog":
                    console.key("b" if context == "finder" else "backspace")
                # Expire the Finder prefix buffer between observations.
                time.sleep(1.3)

    finder.close_to_desktop(driver)
    finder.open_item(driver, "Zprobe", parent_title="Desktop", timeout=30)
    sample("root")
    if args.disabled or args.agent is None:
        return
    finder.dispatch_open(driver, "ProbeAgent", parent_title="Zprobe", timeout=20)
    # Only the diagnostic depends on this capability. No E2E verdict
    # or foreground decision may be inferred from agent availability.
    waits.wait_until(
        lambda: rpc.guest_agent_get_finder_selection().outcome != "agent-absent",
        step="diagnostic agent registration", timeout=15, session=session,
    )
    read("agent")
    if args.list_view:
        menus.select_menu(driver, "View", "as List")
        view = sample("list")["snapshot"]["menuBar"]["menus"]
        if not any(
            item.get("markChar")
            for m in view
            if m["title"] == "View"
            for item in m["items"]
            if item.get("text") == "as List"
        ):
            raise RuntimeError("list view not observed")
    console.key("super-a")
    time.sleep(0.6)
    read("all")
    console.type_text("Beta", delay=0.08)
    time.sleep(1.5)
    pairs("finder", "a")
    # Omit the distinguishing suffix. Capture the miss without opening it.
    console.type_text("Alp", delay=0.08)
    time.sleep(1.5)
    read("ambiguous")
    console.type_text("Alpha", delay=0.08)
    time.sleep(1.5)
    read("suppressed")
    try:
        driver.wait_for(
            lambda snap: finder.front_window_matches(snap, title="Alpha"),
            step="suppressed_open",
            timeout=3,
            capture_bundle_on_failure=False,
        )
    except waits.WaitTimeoutError:
        still = driver.snapshot()
        if not finder.front_window_matches(still, title="Zprobe") or still.find(
            title="Alpha", visible=True
        ):
            raise RuntimeError("suppressed Open inconclusive")
        read("still-closed")
    else:
        raise RuntimeError("suppressed Open produced a target")
    for folder in ("Alpha", "Beta"):
        finder.open_item(driver, folder, parent_title="Zprobe", timeout=30)
        read(folder)
        console.type_text("Twin", delay=0.08)
        time.sleep(1.4)
        read(folder + "-twin")
        console.key("super-w")
        driver.wait_for(lambda snap: finder.front_window_matches(snap, title="Zprobe"))
    # Cooperative setup only. Check recipient independently before sending input.
    rpc.guest_agent_open_app(
        name="SimpleText", creator="ttxt", nonce=secrets.token_hex(8)
    )
    driver.wait_for(
        lambda snap: (
            snap.foreground_process
            and snap.foreground_process.named("SimpleText")
            and snap.front_window()
            and snap.front_window().title == "untitled"
        )
    )
    pairs("text", "x")
    console.key("x")
    time.sleep(1)
    console.key("super-s")

    def dialog_with(snap, label):
        win = snap.front_dialog()
        return (
            snap.foreground_process
            and snap.foreground_process.named("SimpleText")
            and win
            and win.active
            and any(it.text == label and it.actionable for it in win.items)
        )

    # Save and discard dialogs are the intended subjects. Keep health guards
    # active and identify the expected SimpleText dialog before addressing it.
    expected_dialog = guards.GuardPipeline(
        [guards.DSErrGuard(), guards.DiskRepairGuard()]
    )
    driver.wait_for(
        lambda snap: dialog_with(snap, "Save"), guards_pipeline=expected_dialog
    )
    pairs("dialog", "z")
    console.key("esc")
    driver.wait_for(
        lambda snap: (
            snap.foreground_process
            and snap.foreground_process.named("SimpleText")
            and snap.front_window()
            and snap.front_window().title == "untitled"
        ),
        guards_pipeline=expected_dialog,
    )
    console.key("super-q")
    driver.wait_for(
        lambda snap: dialog_with(snap, "Don’t Save") or dialog_with(snap, "Don't Save"),
        guards_pipeline=expected_dialog,
    )
    console.key("super-d")
    driver.wait_for(
        lambda snap: (
            snap.foreground_process and snap.foreground_process.named("Finder")
        ),
        guards_pipeline=expected_dialog,
    )
    console.key("super-alt-w")
    driver.wait_for(finder.is_desktop_front, guards_pipeline=expected_dialog)
    read("desktop")
    # Closing all windows can leave the disc selected. Contrast that with
    # a separate background click on this disposable fixture.
    desktop = driver.wait_for(finder.is_desktop_front, guards_pipeline=expected_dialog)
    finder.click_window(driver, desktop, desktop.front_window())
    read("desktop-click")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("system", type=Path)
    parser.add_argument("agent", type=Path, nargs="?", help="omit for an agent-free fixture")
    parser.add_argument("--pairs", type=int, choices=range(1, 11), default=2)
    parser.add_argument("--vm-off", action="store_true")
    parser.add_argument("--list-view", action="store_true")
    parser.add_argument("--disabled", action="store_true")
    args = parser.parse_args()
    work = Path(tempfile.mkdtemp(prefix="finder-observation-")).resolve()
    print(work)
    disc = fixture(work, args.agent.resolve() if args.agent else None)
    env = dict(
        NS_M18_ATAPI_DEVICE="1",
        NS_M18_ATAPI_IMAGE=str(disc),
        NS_UI_AUTH="1",
        NS_SDL_HIDE_WINDOW="1",
        NS_M18_GUEST_VM_OFF=str(int(args.vm_off)),
    )
    if not args.disabled:
        env.update(NS_GUEST_AGENT_ARM="1", NS_GUEST_AGENT_NONCE=secrets.token_hex(16))
    (work / "ui").mkdir()
    session = GuestSession(
        args.system.resolve(),
        work / "ui",
        profile="newworld-native-product-v0228",
        extra_env=env,
        clone_dest=work / "system.dsk",
        su_mode="off",
        timeout=1500,
        foreground_qualified=True,
        console_transport="shm",
    )
    try:
        observe(session, work, args)
        result = session.shutdown()
        (work / "shutdown.json").write_text(json.dumps(result, default=str))
        if result["exit_code"] != 0 or not result["powerdown"]:
            raise RuntimeError("unclean shutdown")
    finally:
        session.close()


if __name__ == "__main__":
    main()
