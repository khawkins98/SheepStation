#!/usr/bin/env python3
"""SheepSSL qualification lane (#3757): v02.28 x default VM policy x private disk-apps-922 clone.

Opt-in (`make e2e-sheepssl-922`), never part of `make e2e`. One boot per invocation, one browser
(`--browser navigator` first, `ie5` second) and one bridge setting (`--bridge on|off`). The
`sheepssl` pref is pinned explicitly with `--sheepssl on|off` on the command line, so the lane
stays the same arm when the engine default flips (#3757) or the pref becomes tri-state.

Arms, bridge on (each VERIFIED / FAIL / UNMEASURED, scored by `sheepssl_evidence.py`):

* state: one `[SHEEPSSL] state=on` witness; run identity = `pki_ready ca=` inside this run's
  private `NS_SHEEPSSL_DIR` (a fresh directory under the artifacts dir, deleted at the end).
* user-state-untouched: the account's real `~/Library/Application Support/SheepStation/sheepssl`
  is unchanged by the run (the lead's #3757 audit: the bridge used to write there).
* ca-install: the browser fetches `http://10.0.2.2:4430/sheepssl-ca.crt` and its own CA flow is
  driven to the end (Navigator's New Certificate Authority assistant; IE5's dialogs including
  the empty certificate password).
* plain-http: a token page from a loopback HTTP fixture, with no bridge line.
* test-anchors: `[SHEEPSSL] test_anchors=loaded scope=.localhost sha256=<this run's CA>`
  (f2495cb41). The lane passes its throwaway CA as `NS_SHEEPSSL_TEST_ANCHORS`; the engine
  trusts it for `.localhost` upstreams only. Required: it is what makes the local arms honest.
* positive / expired / wronghost / untrusted (local, `*.sheepssl.localhost` fixture on host
  port 443): the PRIMARY verdict. A fresh-token render; `trust:expired`; `trust:wrong-name`;
  `trust:rejected(...)` (self-signed). Each failure needs the error page and
  `upstream_bytes_to_guest=0`.
* public extras (example.com, expired.badssl.com, wrong.host.badssl.com), `--public on` by
  default: reported as `(info)` in the verdict line. They never fail the lane on network
  flakiness (badssl drops about 1 in 10 handshakes, #3749), only on a security finding (an
  untrusted public site verified or relayed).

Tokens: the bridge logs only method, site and first path segment (fe07a5d4c), so every URL
carries the run token as its first segment (`/tok-<8 digits>/...`). The lane keeps default
logging (no `NS_SHEEPSSL_LOG_URLS`), so it qualifies what users run.

* simplify-state (bridge on): the one `[SHEEPSSL] html_simplify=` witness matches `--simplify`
  (#47 slice 4): `default` (the lane's default: no pref, no env) -> `on source=default`, the
  product default through the pref path; `off` (`--sheepssl_simplify off`: the per-Mac pref key, on the command line) ->
  `off source=pref`; `on` (NS_SHEEPSSL_SIMPLIFY=1) -> `on source=env`.
* simplified / view-original (`--simplify default|on`, #47 slices 3-4): the synthetic UTF-8 page
  `/tok-<n>/simple` on the ok host must be rewritten (`html_simplify=rewritten ... link=1` on a
  new connection), then the banner's View original link (clicked, found by colour; typed as a
  recorded fallback) must fetch it unsimplified (`html_simplify=original`) without the marker
  ever reaching the fixture.
* unsimplified (`--simplify off`): the same page on a new connection with no `html_simplify=`
  event at all.

Bridge off: state=off, plain-http, and https-not-bridged (an https://example.com/ attempt
gives zero `[SHEEPSSL] conn=` lines; a public host because the guest keeps 127.0.0.1 local).

* images (simplifier on, #47 slice 5): the synthetic page `/tok-<n>/images` on the ok host
  has a WebP-only `<img>` (`img/a.webp`, magenta), an extension-less URL answering image/webp
  (`img/b`, cyan) and a WebP with alpha (`img/c.webp`, green). The bridge must convert the
  first two to JPEG (`image_convert=rewritten from=webp to=jpeg`) and the third to PNG, and the
  page window's crop must show the magenta and cyan blocks. The green (PNG with alpha) block is
  informative only: it records how each browser draws transparency.

Test-only loopback DNS remap (`sheepssl_test_dns_addr`): Open Transport answers
127.0.0.1 itself ("connection was refused") without sending a SYN to slirp
(observed on live-nav-on6 and ie5-on-2). When `NS_SHEEPSSL_TEST_ANCHORS` is loaded,
slirp's `resolve_dns_request()` remaps 127.0.0.1 A answers for `*.localhost` names to
`192.0.2.80` (`kTestLoopbackRemapHostOrder`), feeds the remapped reply to
`sheepssl_dns_observe()`, and lets Open Transport connect to `192.0.2.80:443` through
slirp -> SheepSSL bridge while `Upstream::connect()` resolves `*.localhost` on the host.


Missing assets, an emulator built without `--with-sheepssl`, a busy port 443 or no OpenSSL
>= 3.4 make the affected arms UNMEASURED, never PASS. GUI steps whose geometry was calibrated
only from the #3749 hand-driven receipts are labelled in result.json (`calibration`).

Never touched: the macOS general pasteboard (`noclipboard true`), keychains, trust settings,
the user's real SheepSSL state. The fixture closes any non-loopback peer before TLS.
"""
from __future__ import annotations

import argparse
import json
import os
import pwd
import shutil
import subprocess
import sys
import time
from contextlib import ExitStack, suppress
from pathlib import Path
from typing import Callable, Optional

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))
from sheeplib import assets as sheep_assets  # noqa: E402

import run_net_fetch_922 as nf  # noqa: E402
import sheepssl_evidence as sx  # noqa: E402
import sheepssl_fixture as fx  # noqa: E402
from sse2e import (  # noqa: E402
    drive,
    fast_path,
    finder as finder_mod,
    guards,
    modal_alert,
    native_nvram,
    ocr,
    uidump,
    vm_policy,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import (  # noqa: E402
    BootAdmissionError,
    FilePollSnapshotTransport,
    LifecycleLeaseError,
    SlotRunner,
    classify_lease_refusal,
    file_sha256,
)

HERE = Path(__file__).resolve().parent
TOOLS = HERE.parent / "tools"
PROFILE = "newworld-native-product-v0228"
DISK_ASSET = "disk-apps-922"
VERDICT_TAG = "SHEEPSSL-922-VERDICT:"
CA_URL = "http://10.0.2.2:4430/sheepssl-ca.crt"
BOOT_TIMEOUT_S = 360  # the 6-minute boot cap (memory: feedback_boot_length_cap_6min)
PUBLIC = {  # optional public extras: (host, expected title or trust reason)
    # example.com answers the token path with 404 and its usual "Example Domain" page
    # (curl, 2026-12-04); the arm accepts any status from a verified upstream.
    "positive-public": ("example.com", "Example Domain"),
    "expired-public": ("expired.badssl.com", "trust:expired"),
    "wronghost-public": ("wrong.host.badssl.com", "trust:wrong-name"),
}
BROWSERS = {
    # Finder path components, the type-select prefix for each, and the app's [APP] name prefix.
    "navigator": (("untitled", "Applications (Mac OS 9)", "Netscape Communicator™ Folder"),
                  ("untitled", "Applications", "Netscape Communicator"), "Netscape"),
    "ie5": (("untitled", "Applications (Mac OS 9)", "Internet Explorer 5"),
            ("untitled", "Applications", "Internet Explorer 5"), "Internet Explorer"),
}
# Navigator's wizard windows, offsets from the window's struct top-left. CALIBRATION: measured
# from the #3749 hand-driven frames (dumps/sheepssl-rel-20261204/f1/nav-ca-*.png, 640x480,
# struct ~(64,46)-(636,438)); not yet exercised by this lane, so a geometry mismatch refuses.
NAV_WIZARD_SIZE = (572, 392)
NAV_WIZARD_TOLERANCE = 12
# name_field: the short-name box on the last page (live-nav-on4 nav-ca-06.png, box (121..247,
# 170..185) at frame origin (63,45)); Finish stays inert while it is empty.
NAV_OFFSETS = {"next": (474, 343), "finish": (86, 343), "cancel": (529, 343), "accept_box": (23, 128),
               "name_field": (121, 132)}
NAV_CA_NAME = "SheepStation e2e"
NAV_CA_TITLE = "Netscape: New Certificate Authority"
NAV_SITE_TITLE = "Netscape: New Site Certificate"
NAV_PROFILE_TITLE = "New Profile Setup"
IE_RULES = (
    modal_alert.KnownModal("ie-ca-sent", "View Certificate Authority",
                           ("You have been sent a Certificate Authority",)),
    modal_alert.KnownModal("ie-pass-define", "OK", ("define a certificate password",)),
    modal_alert.KnownModal("ie-pass-confirm", "OK", ("Confirm the certificate password",)),
    modal_alert.KnownModal("ie-pass-adding", "OK", ("Adding a certificate",)),
    modal_alert.KnownModal("ie-ca-added", "OK", ("has been added successfully",)),
    # IE5 asks for the certificate password at the first secure connection after launch
    # (#3725 r2); the empty password defined above answers it.
    modal_alert.KnownModal("ie-pass-enter", "OK", ("certificate password",)),
)
IE_VISIT_RULES = (
    IE_RULES[-1],
    modal_alert.KnownModal("ie-security-notice", "OK", ("entering a page which is secure",)),
)
NAV_VISIT_RULES = (
    # Navigator shows this modal once on the first HTTPS navigation; dismiss
    # "Don't Show Again" so the underlying document renders and updates its title.
    modal_alert.KnownModal("nav-security-notice", "Don't Show Again",
                           ("requested a secure document",)),
)
VISIT_RULES = {"ie5": IE_VISIT_RULES, "navigator": NAV_VISIT_RULES}


class MissingMedia(FileNotFoundError):
    """A required asset is absent: UNMEASURED."""


# ---------------------------------------------------------------- host state guard

def real_sheepssl_dir() -> Path:
    """The account's real SheepSSL state dir; the bridge resolves it from pw_dir, not $HOME."""
    return Path(pwd.getpwuid(os.getuid()).pw_dir) / "Library/Application Support/SheepStation/sheepssl"


def tree_fingerprint(root: Path) -> dict:
    """Names, sizes and mtimes under `root` (no contents: the CA key lives there)."""
    if not root.exists():
        return {"exists": False}
    entries = {}
    for path in sorted(root.rglob("*")):
        with suppress(OSError):
            st = path.lstat()
            entries[str(path.relative_to(root))] = [st.st_size, st.st_mtime_ns]
    return {"exists": True, "entries": entries}


def score_user_state(before: dict, after: dict) -> sx.Arm:
    if before == after:
        return sx.Arm("user-state-untouched", sx.VERIFIED, "real SheepStation/sheepssl unchanged", "harness")
    changed = sorted(set(after.get("entries", {})) ^ set(before.get("entries", {}))) or ["(metadata)"]
    return sx.Arm("user-state-untouched", sx.FAIL,
                  f"the run changed the user's real SheepSSL state: {changed[:5]} (exists "
                  f"{before.get('exists')}->{after.get('exists')}); another emulator may also have run",
                  "harness", evidence={"before": before, "after": after})


# ---------------------------------------------------------------- arm plan

def plan_arms(bridge: str, public: str, simplify: str = "default") -> list[tuple[str, str, bool]]:
    """(arm name, source, required) for the driven arms, in execution order.

    Bridge on: the local fixture arms are required (the anchor hook makes them decidable);
    public arms are optional extras. Bridge off: the plain control and https-not-bridged.
    With the simplifier on (`--simplify default|on`, #47) the simplified page and its View
    original link are added; with it off (`--simplify off`) the unsimplified page. All three
    are on the local fixture.
    """
    if bridge == "off":
        return [("plain-http", "local", True), ("https-not-bridged", "local", True)]
    arms = [("plain-http", "local", True),
            ("positive", "local", True),
            ("expired", "local", True),
            ("wronghost", "local", True),
            ("untrusted", "local", True)]
    if simplify in ("default", "on"):
        # images (#47 slice 5: WebP/AVIF conversion rides on the simplifier's switch). Every arm
        # on the ok host shares the token segment; each arm's connection window is bounded at
        # both ends (conns_before/conns_after), so the order is free. It once mattered: with an
        # open-ended window, the images page rewritten after View original read as "View
        # original simplified anyway" (live sheepssl-922-20261212-021618).
        arms += [("images", "local", True), ("simplified", "local", True), ("view-original", "local", True)]
    else:
        arms += [("unsimplified", "local", True)]
    if public == "on":
        arms += [(name, "public", False) for name in PUBLIC]
    return arms


def trust_label(bridge: str) -> str:
    return "n/a" if bridge == "off" else "local-anchor"


# ---------------------------------------------------------------- guest UI helpers

def front(runner) -> Optional[uidump.Snapshot]:
    try:
        with uidump.foreground_snapshots():
            return uidump.snapshot(runner.dump_dir, timeout=3.0)
    except (TimeoutError, OSError, RuntimeError, ValueError):
        return None


def title_of(snap: Optional[uidump.Snapshot]) -> Optional[str]:
    """The title of the front-most window that is a page or a modal dialog.

    Navigator keeps untitled modeless windows (its floating Component Bar) above the page
    (live-nav-off2: windows 0 and 1 untitled, the page at 2), so those are skipped. A modal
    window is never looked past: its title, even "", is returned, so an alert covering the
    page can never be scored as the page.
    """
    if snap is None:
        return None
    for win in snap.windows:
        if not win.visible or win.suspect:
            continue
        modality = win._d.get("modality", "none")
        if modality not in ("none", "modeless"):
            return win.title
        if win.title:
            return win.title
    return None


def front_title(runner) -> Optional[str]:
    return title_of(front(runner))


def wait_title(runner, pred: Callable[[str], bool], timeout: float, poll: float = 1.0) -> Optional[str]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        runner.verify(require_live=True)
        title = front_title(runner)
        if title is not None and pred(title):
            return title
        time.sleep(poll)
    return None


def find_window(snap: Optional[uidump.Snapshot], title: str):
    if snap is None:
        return None
    wins = [w for w in snap.windows if w.title == title and w.visible]
    return wins[0] if wins else None


def nav_click(vnc, snap, win, which: str, record: list) -> None:
    sb = win.struct_bounds
    size = (sb.right - sb.left, sb.bottom - sb.top)
    if any(abs(a - b) > NAV_WIZARD_TOLERANCE for a, b in zip(size, NAV_WIZARD_SIZE)):
        raise nf.ObservationUnavailable(f"Navigator wizard {win.title!r} is {size}, calibration {NAV_WIZARD_SIZE}")
    dx, dy = NAV_OFFSETS[which]
    uidump.sync_guest_geometry(vnc, snap)
    point = (sb.left + dx, sb.top + dy)
    vnc.click(*point)
    record.append({"click": which, "point": point, "window": win.title})
    time.sleep(1.5)


def wizard_page_text(vnc, artifacts: Path, win, stem: str) -> Optional[str]:
    """OCR of the wizard body, used only to STEER which button to press (ocr.py rule).

    OCR never scores an arm here. `ocr.OcrUnmeasured` (including OcrUnavailable) falls back
    to the fixed page sequence; the CA arm is still scored only by the bridge's
    `served=ca-der` line and the positive arm's handshake. If OcrUnmeasured ever escapes, the
    lane maps it to UNMEASURED, its INCONCLUSIVE outcome, never FAIL.
    """
    path = artifacts / f"{stem}.png"
    if not nf.capture_evidence(vnc, artifacts, path.name):
        return None
    sb = win.struct_bounds
    try:
        return ocr.read_region(path, (sb.left, sb.top + 30, sb.right, sb.bottom - 60)).text
    except ocr.OcrUnmeasured:
        return None


def navigator_ca_flow(runner, vnc, artifacts: Path) -> dict:
    """Drive Navigator's New Certificate Authority assistant to Finish.

    Pages measured live (live-nav-on3, 2026-12-04): intro [Next]; "A Certificate Authority
    certifies..." [Next]; certificate [Next]; "Are you willing to accept..." with the
    network-sites checkbox [tick ONCE, Next]; possibly a warning page [Next]; the short-name
    page [Finish]. The intro also says "accept this Certificate Authority", so only the
    question "are you willing to accept" identifies the checkbox page. A second tick clears
    the box, and Navigator then shows "By rejecting this Certificate Authority..." with
    Finish; the lane refuses that page instead of finishing a rejection. OCR steers when
    available; otherwise the measured page order is used. Completion = the window is gone
    after Finish on the name page.
    """
    steps: list = []
    record = {"completed": False, "steps": steps, "calibration": "live-nav-on3-2026-12-04", "ocr_steered": False}
    fixed = ["next", "next", "next", "accept", "finish"]
    ticked = False
    for index in range(9):
        snap = front(runner)
        win = find_window(snap, NAV_CA_TITLE)
        if win is None:
            if index == 0:
                record["stopped_at"] = "assistant never appeared"
                return record
            record["completed"] = steps[-1].get("click") == "finish" and steps[-1].get("page") == "name"
            if not record["completed"]:
                record["stopped_at"] = "assistant closed before Finish on the name page"
            return record
        text = wizard_page_text(vnc, artifacts, win, f"nav-ca-{index:02}") or ""
        norm = " ".join(text.lower().split())
        if norm:
            record["ocr_steered"] = True
            if "by rejecting" in norm:
                record["stopped_at"] = "assistant reached the rejection page (checkbox not ticked)"
                return record
            action = ("accept" if "are you willing to accept" in norm else
                      "finish" if "short name" in norm else "next")
        else:
            action = fixed[min(index, len(fixed) - 1)]
        if action == "finish" and not record.get("named"):
            # The short-name box starts empty and Finish does nothing until it has text
            # (live-nav-on4: four Finish clicks on an empty name left the assistant open).
            nav_click(vnc, snap, win, "name_field", steps)
            vnc.type_text(NAV_CA_NAME, delay=0.08)
            record["named"] = True
            time.sleep(0.5)
        if action == "accept":
            if not ticked:
                before = box_darkness(vnc, artifacts, win)
                for _attempt in range(2):
                    nav_click(vnc, snap, win, "accept_box", steps)
                    after = box_darkness(vnc, artifacts, win)
                    if before is not None and after is not None and after - before >= TICK_DARK_DELTA:
                        ticked = True
                        break
                record["tick_darkness"] = [before, after]
                if not ticked:
                    record["stopped_at"] = "accept checkbox did not tick (pixel check)"
                    return record
            action = "next"
        nav_click(vnc, front(runner) or snap, win, action, steps)
        steps[-1]["page"] = "name" if action == "finish" else f"page-{index}"
    record["stopped_at"] = "assistant still open after 9 pages"
    return record


# A tick adds an X to the 10 px box: 44 -> 63 pixels darker than 100 in a 14 px square
# (live-nav-on3 nav-ca-04/05.png). live-nav-on5 lost one tick under load and reached the
# rejection page, so the lane now checks the box before it presses Next.
TICK_DARK_DELTA = 10


def box_darkness(vnc, artifacts: Path, win) -> Optional[int]:
    """Dark pixels around the accept checkbox, or None when no frame could be captured."""
    path = artifacts / "nav-ca-tick-probe.png"
    if not nf.capture_evidence(vnc, artifacts, path.name):
        return None
    dx, dy = NAV_OFFSETS["accept_box"]
    x, y = win.struct_bounds.left + dx, win.struct_bounds.top + dy
    with Image.open(path) as frame:
        crop = frame.convert("L").crop((x - 7, y - 7, x + 7, y + 7))
        return sum(1 for value in crop.tobytes() if value < 100)


def counter_box(struct) -> tuple[int, int, int, int]:
    """New Profile Setup's "N of 10" label, relative to the window frame (live-nav-on2
    terminal.png: frame (125,120)-(515,397), label near (465..510, 338..350))."""
    return (struct.right - 135, struct.bottom - 68, struct.right - 5, struct.bottom - 44)


def profile_counter(runner, vnc, artifacts: Path) -> Optional[bytes]:
    """Pixels of the page counter, or None when the window or a frame is unavailable."""
    win = find_window(front(runner), NAV_PROFILE_TITLE)
    path = artifacts / "nav-profile-probe.png"
    if win is None or not nf.capture_evidence(vnc, artifacts, path.name):
        return None
    with Image.open(path) as frame:
        return frame.convert("RGB").crop(counter_box(win.struct_bounds)).tobytes()


def navigator_startup(runner, vnc, artifacts: Path, record: dict) -> None:
    """A fresh clone has no Navigator profile: accept New Profile Setup's defaults (Return),
    then Cancel the startup New Site Certificate for the CCK home page (www.apple.com, #3756),
    which must never be accepted: with the CA installed that page makes Navigator quit.

    Some pages keep Next dimmed until a field is filled: page 2 (Your Name) and page 6 (Mail
    server user name), measured live 2026-12-04 (live-nav-on, live-nav-on2). UIDUMP sees this
    wizard as a document window with one button and none of its text, so pages cannot be
    read structurally. Instead the lane compares the "N of 10" page counter before and after
    each Return. An unchanged counter means Next was dimmed, so it types a filler into the
    focused field and tries again. The filler is never a real name or address.
    """
    presses, fills = 0, []
    while presses < 24 and wait_title(runner, lambda t: t == NAV_PROFILE_TITLE, 20 if presses == 0 else 4):
        before = profile_counter(runner, vnc, artifacts)
        vnc.key("return")
        presses += 1
        time.sleep(1.5)
        after = profile_counter(runner, vnc, artifacts)
        if before is not None and after is not None and before == after:
            if len(fills) >= 4:
                break
            vnc.type_text("sheepssl", delay=0.08)
            fills.append(presses)
            time.sleep(0.5)
    record["profile_returns"] = presses
    record["profile_fills_after_return"] = fills
    if wait_title(runner, lambda t: t == NAV_PROFILE_TITLE, 1):
        raise nf.ObservationUnavailable(f"New Profile Setup still open after {presses} Returns")
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        snap = front(runner)
        win = find_window(snap, NAV_SITE_TITLE)
        if win is not None:
            nav_click(vnc, snap, win, "cancel", record.setdefault("site_cert_cancels", []))
            continue
        title = front_title(runner)
        if title and title.startswith("Netscape:") and title not in (NAV_SITE_TITLE, NAV_CA_TITLE):
            break
        time.sleep(1.0)
    nf.capture_evidence(vnc, artifacts, "navigator-started.png")


def _dialog_text(snap: uidump.Snapshot) -> str:
    return " ".join(modal_alert.classify(snap).text.lower().split())


def _advance_ie_dialog(runner, vnc, snap: uidump.Snapshot, button: uidump.Item,
                       *, label: str, record: dict, timeout: float = 10.0) -> bool:
    """Click `button` and wait for the modal to close OR change text in-place.

    IE5's CA assistant reuses one DialogRecord pointer across steps (verified live
    in ie5-on-1: ie-ca-sent transitioned in-place on 0x0eb14160 to 'following values'),
    so modal_alert.dismiss_known() (which keys on ptr removal) sees the pointer stay live.
    """
    before_text = _dialog_text(snap)
    uidump.sync_guest_geometry(vnc, snap)
    vnc.held_click(*button.rect.center, settle=1.0)
    record.setdefault("dismissed", []).append(label)
    deadline = time.monotonic() + timeout
    streak = 0
    while time.monotonic() < deadline:
        runner.verify(require_live=True)
        after = front(runner)
        if after is not None and after.windows:
            dlg = after.front_dialog()
            if dlg is None or _dialog_text(after) != before_text:
                streak += 1
                if streak >= 2:
                    return True
            else:
                streak = 0
        time.sleep(0.3)
    record["stopped_at"] = f"clicked {button.text!r} on {label!r} but dialog did not advance within {timeout}s"
    return False


def ie_ca_flow(runner, vnc, artifacts: Path) -> dict:
    """IE5: View Certificate Authority, tick both boxes, Accept, empty password x3, added OK."""
    record: dict = {"completed": False, "dismissed": [], "calibration": "uidump-item-titles"}
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline and not record["completed"]:
        runner.verify(require_live=True)
        snap = front(runner)
        dlg = snap.front_dialog() if snap else None
        if dlg is None:
            time.sleep(1.0)
            continue
        verdict = modal_alert.classify(snap)
        if "following values" in verdict.text.lower():
            uidump.sync_guest_geometry(vnc, snap)
            for target in ("forgery", "trust the issuer"):
                cur = front(runner)
                cur_dlg = cur.front_dialog() if cur else None
                if cur_dlg is None:
                    break
                for item in cur_dlg.items:
                    if item.type == "checkbox" and not item.checked and target in item.text.lower():
                        vnc.held_click(*item.rect.center, settle=1.0)
                        record["dismissed"].append(f"tick:{item.text}")
                        time.sleep(0.5)
                        break
            snap = front(runner)
            cur_dlg = snap.front_dialog() if snap else None
            accept = [i for i in (cur_dlg.items if cur_dlg else ())
                      if i.text == "Accept" and i.enabled and not i.dimmed]
            if not accept:
                record["stopped_at"] = "Accept stayed dimmed after ticking"
                return record
            if not _advance_ie_dialog(runner, vnc, snap, accept[0], label="Accept", record=record):
                return record
            continue
        found = modal_alert.match_known(snap, IE_RULES[:5])
        if found is None:
            if verdict.awaiting_input:
                record["stopped_at"] = (
                    f"unhandled modal: title={verdict.title!r} text={verdict.text!r} "
                    f"buttons={verdict.buttons}"
                )
                return record
            time.sleep(1.0)
            continue
        rule, _win, button = found
        if not _advance_ie_dialog(runner, vnc, snap, button, label=rule.name, record=record):
            return record
        if rule.name == "ie-ca-added":
            record["completed"] = True
    if not record["completed"]:
        record.setdefault("stopped_at", "no 'added successfully' within 90 s")
    nf.capture_evidence(vnc, artifacts, "ie-ca-done.png")
    return record


def open_url(vnc, url: str) -> dict:
    """Cmd-L (Navigator: Open Page dialog; IE5: address field), the URL, Return."""
    nf.chord(vnc, "super-l")
    time.sleep(1.0)
    echo = nf.type_url(vnc, url)
    vnc.key("return")
    return echo


def _dismiss_visit_modals(runner, vnc, rules: tuple[modal_alert.KnownModal, ...], rec: dict) -> None:
    """Answer known per-browser modals on the front dialog; fall back for reused/inactive fronts."""
    for _ in range(3):
        snap = front(runner)
        if snap is None or snap.front_dialog() is None:
            return
        matched = modal_alert.match_known(snap, rules)
        if matched is None:
            verdict = modal_alert.classify(snap)
            if verdict.awaiting_input:
                rec.setdefault("unhandled_modals", []).append(verdict.to_dict())
            return
        rule, _win, button = matched
        try:
            d = modal_alert.dismiss_known(vnc, runner.dump_dir, (rule,), snap=snap, timeout=8)
        except modal_alert.ModalUnmeasured as exc:
            rec.setdefault("modal_notes", []).append(str(exc))
            # Why: IE5's Security Notice modal (r2-ie5-on) sits frontmost while win.active
            # reports False despite modalActive=True (making snap.clickable() false) or reuses
            # DialogRecord pointers; click the matched front button via _advance_ie_dialog.
            if not _advance_ie_dialog(runner, vnc, snap, button, label=rule.name, record=rec, timeout=8.0):
                return
            continue
        if d is None:
            return
        rec.setdefault("dismissed", []).append(d.rule.name)


def visit(runner, vnc, artifacts: Path, browser: str, url: str, stem: str, *,
          done: Callable[[sx.Evidence], bool], titles: tuple[str, ...], timeout: float) -> dict:
    """Submit `url`, answer known IE password prompts, return the last front title.

    Waits until the bridge/fixture predicate `done` holds AND the front title is one of
    `titles` (the expected page or the bridge error page), or until `timeout`.
    """
    # A browser alert left from the previous step would swallow the URL keys (live-nav-off1:
    # Navigator's start-up "no common encryption" alert for its CCK https home page ate the
    # plain-HTTP arm). Record what it said, then answer it with Return (its default button).
    pre: list = []
    for _ in range(3):
        snap = front(runner)
        if snap is None or snap.front_dialog() is None:
            break
        verdict = modal_alert.classify(snap)
        pre.append({"title": verdict.title, "text": verdict.text, "buttons": verdict.buttons})
        vnc.key("return")
        time.sleep(1.5)
    rec: dict = {"url": url, "pre_dismissed": pre, "title": None, "done": False}
    rec["input"] = open_url(vnc, url)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        time.sleep(2.0)
        runner.verify(require_live=True)
        rules = VISIT_RULES.get(browser)
        if rules:
            _dismiss_visit_modals(runner, vnc, rules, rec)
        rec["done"] = done(sx.parse(runner.log_text()))
        title = front_title(runner)
        rec["title"] = title
        if rec["done"] and title is not None and any(sx.title_matches(title, t) for t in titles):
            break
    nf.capture_evidence(vnc, artifacts, f"{stem}.png")
    return rec


# ---------------------------------------------------------------- run

def _launch_browser(runner, vnc, driver, artifacts: Path, browser: str, pipeline) -> None:
    components, selections, app_prefix = BROWSERS[browser]
    if browser == "ie5":
        nf.open_browser_folders(runner, vnc, artifacts, list(components))
        nf.launch_ie5(driver, runner, vnc, artifacts, folder_title=components[-1], guards_pipeline=pipeline)
        return
    # Foreground-qualified Finder waits (#64); see nf.finder_snapshot_transport.
    finder = nf.finder_navigation_driver(runner, vnc, artifacts, guards_pipeline=pipeline)
    with nf.finder_navigation_unmeasured():
        finder_mod.close_to_desktop(finder, timeout=60.0)
        for index, (component, selection) in enumerate(zip(components, selections)):
            finder_mod.open_item(finder, component, selection_name=selection,
                                 parent_title="Desktop" if index == 0 else components[index - 1],
                                 key_delay=0.1, timeout=20.0)
        since = finder_mod.dispatch_open(
            finder, "Netscape Communicator", parent_title=components[-1],
            key_delay=0.08, select_settle=uidump.FINDER_SELECT_SETTLE, clear=False,
            cursor=lambda: len(runner.log_text().splitlines()),
        )
        vnc.key_up("super")
    try:
        waits.wait_for_app_event(runner.log_text, lambda e: e.app.startswith(app_prefix), cursor=since,
                                 step="navigator_launch", timeout=60.0, guards_pipeline=pipeline,
                                 session=runner, artifacts_dir=artifacts, clock=time.monotonic, sleep=time.sleep)
    except waits.WaitTimeoutError as exc:
        raise RuntimeError("Navigator did not launch") from exc


def _local_url(names: fx.RunNames, arm: str) -> str:
    return f"https://{names.host(arm)}{names.path(arm)}"


# ---------------------------------------------------------------- #47 simplifier arms

def _conn_keys(runner) -> list[list[int]]:
    """Bridge connections logged so far: a later arm counts only connections after these."""
    return [list(k) for k in sx.parse(runner.log_text()).conns]


def _page_window(snap: Optional[uidump.Snapshot]):
    """The front page window (title_of's choice) as a uidump window, or None."""
    title = title_of(snap)
    return find_window(snap, title) if title else None


def _guest_scale(snap: Optional[uidump.Snapshot], frame: Image.Image) -> float:
    """Captured-frame pixels per guest pixel (1.0 unless the guest runs a smaller mode)."""
    screen = snap.raw.get("screen") if snap is not None and isinstance(snap.raw, dict) else None
    width = screen.get("width") if isinstance(screen, dict) else None
    return frame.width / width if width else 1.0


def _window_box(snap, win, frame: Image.Image) -> tuple[int, int, int, int]:
    k = _guest_scale(snap, frame)
    sb = win.struct_bounds
    return (max(0, int(sb.left * k)), max(0, int(sb.top * k)),
            min(frame.width, int(sb.right * k)), min(frame.height, int(sb.bottom * k)))


def crop_window(artifacts: Path, frame_name: str, snap: Optional[uidump.Snapshot], out_name: str) -> Optional[str]:
    """Save the front page window alone from a captured guest frame (no full-screen evidence)."""
    win = _page_window(snap)
    src = artifacts / frame_name
    if win is None or not src.exists():
        return None
    with Image.open(src) as frame:
        box = _window_box(snap, win, frame)
        if box[2] <= box[0] or box[3] <= box[1]:
            return None
        frame.crop(box).save(artifacts / out_name)
    return out_name


def _is_banner_grey(p) -> bool:
    # The banner's bgcolor #e8e8e8 lands as (232,232,232) in both browsers' frames (measured
    # live 2026-12-11, Navigator). Platinum window chrome is 221 or 238, outside this band.
    return p[0] == p[1] == p[2] and 228 <= p[0] <= 236


def _is_link_blue(p) -> bool:
    return p[2] >= 150 and p[0] <= 100 and p[1] <= 100


def find_link(frame: Image.Image, box: tuple[int, int, int, int]) -> Optional[tuple[int, int]]:
    """Centre (frame pixels) of the blue link text on the simplifier banner inside `box`.

    The banner is a full-width #e8e8e8 bar, so only rows where that grey covers at least 30% of
    the box count, and only blue pixels with banner grey within 4 px beside them. That excludes
    the browsers' toolbars and Navigator's floating Component Bar, whose blue icons sit on
    Platinum grey (the first live run, which searched the yellow page's bounding box, clicked
    Navigator's Home button). The fixture page has no link of its own. None when no banner row
    or no blue text on it is found.
    """
    px = frame.convert("RGB").load()
    left, top, right, bottom = box
    need = max(1, int(0.3 * (right - left)))
    blue = []
    for y in range(top, bottom):
        grey = [x for x in range(left, right) if _is_banner_grey(px[x, y])]
        if len(grey) < need:
            continue
        for x in range(left, right):
            if _is_link_blue(px[x, y]) and any(
                    left <= x + d < right and _is_banner_grey(px[x + d, y]) for d in (-4, -3, -2, -1, 1, 2, 3, 4)):
                blue.append((x, y))
    if not blue:
        return None
    first = min(y for _x, y in blue)
    line = [(x, y) for x, y in blue if y <= first + 12]
    return ((min(x for x, _ in line) + max(x for x, _ in line)) // 2,
            (min(y for _, y in line) + max(y for _, y in line)) // 2)


def click_view_original(runner, vnc, artifacts: Path) -> dict:
    """Click the banner's View original link, found by colour in the front page window."""
    rec: dict = {"method": None}
    snap = front(runner)
    win = _page_window(snap)
    frame_name = "simplified-link-probe.png"
    if win is None or not nf.capture_evidence(vnc, artifacts, frame_name):
        rec["stopped_at"] = "no page window or no frame"
        return rec
    with Image.open(artifacts / frame_name) as frame:
        k = _guest_scale(snap, frame)
        at = find_link(frame, _window_box(snap, win, frame))
    if at is None:
        rec["stopped_at"] = "no blue link on a banner row"
        return rec
    gx, gy = int(at[0] / k), int(at[1] / k)
    rec.update(frame_point=list(at), guest_point=[gx, gy], method="click")
    uidump.sync_guest_geometry(vnc, snap)
    vnc.held_click(gx, gy, settle=1.0)
    return rec


def _drive_simplifier_arm(ctx: dict, name: str, args) -> dict:
    runner, vnc, artifacts, names = ctx["runner"], ctx["vnc"], ctx["artifacts"], ctx["names"]
    host, seg, title = names.host("ok"), names.segment(), fx.simple_title(names)
    before = _conn_keys(runner)
    want = "html_simplify=original" if name == "view-original" else "html_simplify=rewritten"

    def seen(ev) -> bool:
        keys = {tuple(k) for k in before}
        return any(c.key not in keys and any(line.startswith(want) for line in c.lines)
                   for c, r in ev.requests_for(host) if r.segment == seg)

    def relayed(ev) -> bool:
        # Off: no html_simplify line will ever come, so "done" is a new connection for the token
        # that reached the upstream (as the positive arm's `bridged`); with the page's title on
        # screen the response has been relayed. The scorer checks that it carried no event.
        keys = {tuple(k) for k in before}
        return any(c.key not in keys and (c.upstream or c.outcome)
                   for c, r in ev.requests_for(host) if r.segment == seg)

    if name == "unsimplified":
        rec = visit(runner, vnc, artifacts, args.browser, f"https://{host}{fx.simple_path(names)}", name,
                    done=relayed, titles=(title,), timeout=35)
    elif name == "simplified":
        rec = visit(runner, vnc, artifacts, args.browser, f"https://{host}{fx.simple_path(names)}", name,
                    done=seen, titles=(title,), timeout=35)
    else:
        click = click_view_original(runner, vnc, artifacts)
        rec = {"click": click, "title": None, "done": False}
        if click.get("method") != "click":
            # Fallback: type the link's URL. That still tests the marker, not the link.
            rec["input"] = open_url(vnc, f"https://{host}{fx.simple_path(names)}?{sx.SIMPLIFY_ORIGINAL_MARKER}")
            click["method"] = "typed"
        deadline = time.monotonic() + 35
        while time.monotonic() < deadline:
            time.sleep(2.0)
            runner.verify(require_live=True)
            rec["done"] = seen(sx.parse(runner.log_text()))
            rec["title"] = front_title(runner)
            if rec["done"] and rec["title"] is not None and sx.title_matches(rec["title"], title):
                break
        nf.capture_evidence(vnc, artifacts, f"{name}.png")
    rec["conns_before"] = before
    rec["window_png"] = crop_window(artifacts, f"{name}.png", front(runner), f"{name}-window.png")
    return rec


# ---------------------------------------------------------------- #47 slice 5 images arm

def _is_colour(p, want: tuple[int, int, int]) -> bool:
    # JPEG at quality 0.8 moves a flat colour by a few levels; 48 is far from every other colour
    # on the white page and the platinum chrome.
    return all(abs(int(a) - b) <= 48 for a, b in zip(p[:3], want))


def count_image_pixels(crop: Path) -> dict:
    """Pixels of each fixture image's colour in the page window's crop."""
    counts = {name: 0 for name in fx.IMAGES}
    with Image.open(crop) as im:
        rgb = im.convert("RGB")
        data = rgb.tobytes()
    for i in range(0, len(data), 3):
        p = data[i:i + 3]
        for name, (_size, colour, _alpha) in fx.IMAGES.items():
            if _is_colour(p, colour):
                counts[name] += 1
    return counts


def images_expectation(scale: float) -> dict:
    """What score_images expects per fixture image: the converted event's `in=` size and target
    type, the opaque area in captured-frame pixels, and whether the arm requires it."""
    out = {}
    for name, ((w, h), _colour, alpha) in fx.IMAGES.items():
        out[name] = {"in": f"{w}x{h}", "to": "png" if alpha else "jpeg",
                     "expected_px": int(w * h * (0.5 if alpha else 1.0) * scale * scale), "required": not alpha}
    return out


def _drive_images_arm(ctx: dict, args) -> dict:
    runner, vnc, artifacts, names = ctx["runner"], ctx["vnc"], ctx["artifacts"], ctx["names"]
    host, seg, title = names.host("ok"), names.segment(), fx.images_title(names)
    try:
        for image in fx.IMAGES:
            fx.image_bytes(image)
    except fx.FixtureUnavailable as exc:
        return {"skipped": str(exc)}
    before = _conn_keys(runner)

    def converted(ev) -> bool:
        keys = {tuple(k) for k in before}
        conns = {c.key: c for c, r in ev.requests_for(host) if r.segment == seg and c.key not in keys}
        done = [line for c in conns.values() for line in c.lines if line.startswith("image_convert=")]
        return len(done) >= len(fx.IMAGES)

    rec = visit(runner, vnc, artifacts, args.browser, f"https://{host}{fx.images_path(names)}", "images",
                done=converted, titles=(title,), timeout=45)
    # The last image response can land just before the browser paints it.
    time.sleep(3.0)
    rec["conns_before"] = before
    snap = front(runner)
    if nf.capture_evidence(vnc, artifacts, "images.png"):
        with Image.open(artifacts / "images.png") as frame:
            rec["scale"] = _guest_scale(snap, frame)
    rec["window_png"] = crop_window(artifacts, "images.png", snap, "images-window.png")
    rec["pixels"] = count_image_pixels(artifacts / rec["window_png"]) if rec["window_png"] else None
    return rec


def _execute_arms(ctx: dict, plan: list, args) -> dict:
    """Drive every planned arm; return per-arm drive records (scored after shutdown)."""
    runner, vnc, artifacts, names = ctx["runner"], ctx["vnc"], ctx["artifacts"], ctx["names"]
    drives: dict = {}

    def bridged(host):
        return lambda ev: any(c.upstream or (c.outcome or {}).get("outcome") for c, _ in ev.requests_for(host))

    for name, source, _required in plan:
        before = _conn_keys(runner)
        if name in ("simplified", "view-original", "unsimplified"):
            if ctx.get("tls") is None:
                drives[name] = {"skipped": ctx.get("tls_unavailable", "fixture unavailable")}
                continue
            drives[name] = _drive_simplifier_arm(ctx, name, args)
        elif name == "plain-http":
            url = f"http://10.0.2.2:{ctx['plain'].port}{ctx['plain'].path}"
            drives[name] = visit(runner, vnc, artifacts, args.browser, url, name,
                                 done=lambda _ev: bool(ctx["plain"].rows()), titles=(ctx["plain"].title,), timeout=30)
        elif name == "https-not-bridged":
            # A public host, not the .localhost fixture: Open Transport answers 127.0.0.1 itself
            # ("connection was refused", live-nav-on6) and never sends it to slirp, so a local
            # attempt would give zero bridge lines whether the bridge was on or off.
            drives[name] = visit(runner, vnc, artifacts, args.browser, f"https://example.com{names.segment()}/",
                                 name, done=lambda _ev: True, titles=(), timeout=20)
            drives[name]["attempted"] = drives[name]["input"].get("complete", False)
            # The pre-existing "no common encryption" / connection alert: dismiss with Return.
            vnc.key("return")
        elif name == "images":
            if ctx.get("tls") is None:
                drives[name] = {"skipped": ctx.get("tls_unavailable", "fixture unavailable")}
                continue
            drives[name] = _drive_images_arm(ctx, args)
        elif source == "local":
            arm = "ok" if name == "positive" else name
            if ctx.get("tls") is None:
                drives[name] = {"skipped": ctx.get("tls_unavailable", "fixture unavailable")}
                continue
            titles = (names.title(arm),) if arm == "ok" else (sx.ERROR_TITLE_TRUST,)
            drives[name] = visit(runner, vnc, artifacts, args.browser, _local_url(names, arm), name,
                                 done=bridged(names.host(arm)), titles=titles + (sx.ERROR_TITLE_TRUST,), timeout=35)
        else:
            host, _ = PUBLIC[name]
            url = f"https://{host}{names.segment()}/"
            drives[name] = visit(runner, vnc, artifacts, args.browser, url, name, done=bridged(host),
                                 titles=("Example Domain", sx.ERROR_TITLE_TRUST, sx.ERROR_TITLE_IO), timeout=40)
        # The arm's window ends here: connections logged after this belong to later arms (#47
        # slice 5 review, #82). All per-arm scorers read [conns_before, conns_after].
        if isinstance(drives.get(name), dict) and "skipped" not in drives[name]:
            drives[name].setdefault("conns_before", before)
            drives[name]["conns_after"] = _conn_keys(runner)
    return drives


def score_all(log: str, ctx: dict, plan: list, drives: dict, args) -> list[sx.Arm]:
    ev = sx.parse(log)
    names: fx.RunNames = ctx["names"]
    arms = [sx.score_state(ev, expect_on=args.bridge == "on")]
    if args.bridge == "on":
        arms.append(sx.score_simplify_state(ev, expect=getattr(args, "simplify", "default")))
        arms.append(sx.score_test_anchors(ev, ctx.get("ca_sha256")))
        arms.append(sx.score_ca_served(ev, ctx.get("ca_flow", {}), browser=args.browser))
    tls_rows = ctx["tls"].rows() if ctx.get("tls") else None
    for name, source, required in plan:
        d = drives.get(name, {})
        title = d.get("title")
        if name in ("simplified", "view-original", "unsimplified"):
            host, path = names.host("ok"), fx.simple_path(names)
            common = dict(host=host, path=path, title=title, expected_title=fx.simple_title(names),
                          fixture_rows=tls_rows, conns_before=d.get("conns_before", []),
                          conns_after=d.get("conns_after"))
            if "skipped" in d:
                arm = sx.Arm(name, sx.UNMEASURED, d["skipped"], "local", required)
            elif name == "simplified":
                arm = sx.score_simplified(ev, **common)
            elif name == "unsimplified":
                arm = sx.score_unsimplified(ev, **common)
            else:
                arm = sx.score_view_original(ev, **common, method=(d.get("click") or {}).get("method") or "none")
        elif name == "plain-http":
            arm = sx.score_plain(ev, fixture_rows=ctx["plain"].rows(), host_port=f"10.0.2.2:{ctx['plain'].port}",
                                 path=ctx["plain"].path, expected_title=ctx["plain"].title, title=title)
        elif name == "https-not-bridged":
            arm = sx.score_https_not_bridged(ev, host=names.host("ok"), attempted=bool(d.get("attempted")))
        elif name == "images":
            if "skipped" in d:
                arm = sx.Arm(name, sx.UNMEASURED, d["skipped"], "local", required)
            else:
                arm = sx.score_images(ev, host=names.host("ok"), path=fx.images_path(names), title=title,
                                      expected_title=fx.images_title(names), fixture_rows=tls_rows,
                                      conns_before=d.get("conns_before", []), conns_after=d.get("conns_after"),
                                      pixels=d.get("pixels"),
                                      images=images_expectation(d.get("scale", 1.0)))
        elif source == "local":
            key = "ok" if name == "positive" else name
            common = dict(name=name, host=names.host(key), path=names.path(key), title=title,
                          fixture_rows=tls_rows, source="local", required=required,
                          conns_before=d.get("conns_before"), conns_after=d.get("conns_after"))
            if "skipped" in d:
                arm = sx.Arm(name, sx.UNMEASURED, d["skipped"], "local", required)
            elif name == "positive":
                arm = sx.score_positive(ev, expected_title=names.title("ok"), **common)
            elif name == "untrusted":
                arm = sx.score_trust_failure(ev, expected_reason="trust:rejected(", **common)
            else:
                arm = sx.score_trust_failure(ev, expected_reason={"expired": "trust:expired",
                                                                 "wronghost": "trust:wrong-name"}[name], **common)
        else:
            host, expect = PUBLIC[name]
            common = dict(name=name, host=host, path=names.segment() + "/", title=title,
                          fixture_rows=None, source="public", required=required,
                          conns_before=d.get("conns_before"), conns_after=d.get("conns_after"))
            arm = (sx.score_positive(ev, expected_title=expect, **common) if name == "positive-public"
                   else sx.score_trust_failure(ev, expected_reason=expect, **common))
        arms.append(arm)
    return arms


def run(args) -> int:
    artifacts = args.artifact_dir.resolve()
    artifacts.mkdir(parents=True, exist_ok=False)
    result: dict = {"schema_version": 1, "verdict": "UNMEASURED", "profile": PROFILE, "browser": args.browser,
                    "bridge": args.bridge, "simplify": args.simplify, "arm": "v02.28 x default VM policy (#3451) x private disk-apps-922 clone",
                    "argv": sys.argv, "refusals": [], "arms": []}
    arms: list[sx.Arm] = []
    runner = vnc = monitor = None
    user_dir = real_sheepssl_dir()
    user_before = tree_fingerprint(user_dir)
    state_dir = fx.private_dir(artifacts, "sheepssl-state-")
    pki_dir = fx.private_dir(artifacts, "fixture-pki-")
    work = artifacts / "work"
    work.mkdir()
    load = artifacts / "load.log"
    names = fx.RunNames(fx.new_token())
    ctx: dict = {"artifacts": artifacts, "names": names}
    result.update(token=names.token, state_dir=str(state_dir))
    plan = plan_arms(args.bridge, args.public, args.simplify)
    with ExitStack() as stack:
        try:
            result["admission"] = nf._shared_boot_admission()
            source = args.system
            if source is None:
                resolved = sheep_assets.resolve(DISK_ASSET)
                if not resolved.ok:
                    raise MissingMedia(f"missing asset {DISK_ASSET}: {resolved.describe_remedy()}")
                source = resolved.path
            source = source.resolve()
            if not source.is_file():
                raise MissingMedia(f"system disk absent: {source}")
            result["source_sha256"] = file_sha256(source)
            media = work / "system.dsk"
            nf._clone_disk(source, media)
            nf._apply_su_schedule("off", source, media, result)
            nf._apply_ie_home("blank", source, media, result)
            ctx["plain"] = stack.enter_context(fx.PlainFixture(names, receipts=artifacts / "plain-fixture.jsonl"))
            env = {
                "NS_UI_AUTH": "1",
                "NS_INPUT_LOCKOUT": "1",
                "NS_M18_ATAPI_DEVICE": "1",
                "NS_UI_FOREGROUND_SNAPSHOT": "1",
                "NS_SHEEPSSL_DIR": str(state_dir),
                # slirp_dest_blocked() (SheepShaver/src/slirp/tcp_subr.c, PR #129) refuses
                # guest TCP connections to 10.0.2.2:<port> unless opted in. This lane's
                # plain-HTTP control fetches from its own ephemeral loopback fixture.
                "NS_SLIRP_ALLOW_HOST_LOOPBACK": "1",
            }
            if args.bridge == "on":
                try:
                    pki = fx.Pki.create(pki_dir, names)
                    result["pki"] = pki.receipt()
                    tls = fx.TlsFixture(names, pki, port=args.fixture_port, receipts=artifacts / "tls-fixture.jsonl")
                    ctx["tls"] = stack.enter_context(tls)
                    ctx["tls"].health(pki.ca_pem)
                    result["tls_fixture"] = {"port": tls.port, "bind_errors": tls.bind_errors}
                    # f2495cb41: trusted for .localhost upstreams only, in this process only.
                    env["NS_SHEEPSSL_TEST_ANCHORS"] = str(pki.ca_pem)
                    if args.simplify == "on":
                        env["NS_SHEEPSSL_SIMPLIFY"] = "1"
                    ctx["ca_sha256"] = pki.ca_sha256
                except fx.FixtureUnavailable as exc:
                    # Without the fixture there is no anchor and no required local arm, so a
                    # boot would measure nothing (live-nav-on5: another process held :443).
                    result["tls_fixture"] = {"unavailable": str(exc)}
                    raise nf.ObservationUnavailable(f"local fixture unavailable before boot: {exc}") from None
            subprocess.run([str(TOOLS / "diagnostics" / "ns-loadgate.sh"), "sample", "--phase", "pre", "--log", str(load)], check=False)
            monitor = subprocess.Popen([str(TOOLS / "diagnostics" / "ns-loadgate.sh"), "monitor", "--log", str(load),
                                        "--interval", "5", "--duration", str(BOOT_TIMEOUT_S)])
            emulator_args = ("--mousebus", "adb", "--noclipboard", "true", "--sheepssl", args.bridge,
                             "--host_domain", "localhost")
            if args.simplify == "off":
                # #47 slice 4: Off goes through the same pref key Mac Settings writes
                # (`sheepssl_simplify`), here given on the command line; the app's own writer is
                # covered by its Rust tests and the set-sheepssl-simplify acceptance verb, not by
                # this lane. `default` sets neither pref nor env, so it measures the default.
                emulator_args += ("--sheepssl_simplify", "off")
            runner = SlotRunner(media, artifacts / "ui", args.slot, profile=PROFILE, extra_env=env,
                                emulator_args=emulator_args, timeout=BOOT_TIMEOUT_S, slot_exclusive=False,
                                functional_admission=result["admission"].get("mode") == "exclusive",
                                native=native_nvram.launch_inputs("off"))
            runner.label = f"sheepssl-e2e-{names.token}"
            ctx["runner"] = runner
            runner.start()
            _, provenance, launch = nf._validate_provenance(runner)
            result.update(provenance=provenance, launch=launch)
            if not drive._await_ready(runner, 150):
                raise RuntimeError("Finder READY not observed")
            waits.restore_settle(12.0, reason="post-READY mode switch and Desktop RESTORE settle "
                                 "(READINESS-WAITS.md §5)", guards_pipeline=None, session=runner,
                                 capture_bundle_on_failure=False, clock=time.monotonic, sleep=time.sleep)
            result["finder_answer_s"] = nf._await_finder_answers(runner, timeout=30)
            result["plan"] = plan
            vnc = runner.attach_console()
            ctx["vnc"] = vnc
            pipeline = guards.GuardPipeline([guards.DSErrGuard(), guards.DiskRepairGuard(),
                                             guards.SoftwareUpdateGuard()])
            driver = UiDriver(session=runner, vnc=vnc, snapshot_transport=FilePollSnapshotTransport(runner.dump_dir),
                              dump_dir=runner.dump_dir, artifacts_dir=artifacts, guard_pipeline=pipeline,
                              clock=time.monotonic, sleep=time.sleep)
            nf.capture_evidence(vnc, artifacts, "ready.png")
            _launch_browser(runner, vnc, driver, artifacts, args.browser, pipeline)
            if args.browser == "navigator":
                navigator_startup(runner, vnc, artifacts, result.setdefault("navigator_startup", {}))
            if args.bridge == "on":
                open_url(vnc, CA_URL)
                time.sleep(3.0)
                ctx["ca_flow"] = (navigator_ca_flow if args.browser == "navigator" else ie_ca_flow)(
                    runner, vnc, artifacts)
                result["ca_flow"] = ctx["ca_flow"]
                if not ctx["ca_flow"].get("completed"):
                    # Every later arm would type into the open assistant (live-nav-on3) and
                    # spend the 360 s boot cap; stop here, UNMEASURED.
                    raise nf.ObservationUnavailable(f"CA flow incomplete: {ctx['ca_flow'].get('stopped_at')}")
            result["drives"] = _execute_arms(ctx, plan, args)
            if args.browser == "ie5":
                nf.quit_ie5(driver, runner, vnc, artifacts, guards_pipeline=pipeline)
            else:
                with suppress(Exception):
                    nf.chord(vnc, "super-q")
                    time.sleep(3.0)
            runner.request_shutdown()
            code = runner.wait(60)
            log = runner.log_text()
            (artifacts / "emulator.log").write_text(log)
            if code != 0 or not drive.clean_shutdown(code, log):
                result["refusals"].append(f"authentic shutdown incomplete (exit={code})")
            result["dserr"] = nf._screen.dserr_from_log(log)
            if result["dserr"]["status"] != "clean":
                arms.append(sx.Arm("dserr", sx.FAIL if result["dserr"]["status"] != "unmeasured" else sx.UNMEASURED,
                                   f"$AF0 {result['dserr']['status']}", "engine"))
            result["vm"] = vm_policy.read(log).to_dict()
            for failure in nf.arm_witness_failures(log):
                result["refusals"].append(failure)
            if "[GMAC-NET] backend=slirp attached=1" not in log:
                result["refusals"].append("slirp GMAC witness missing")
            if args.bridge == "on":
                identity = sx.run_identity(sx.parse(log), str(state_dir))
                if identity:
                    result["refusals"].append(f"run identity: {identity}")
            result["bootLogReceipts"] = fast_path.receipts(log, runner="sheepssl-922")
            arms += score_all(log, ctx, plan, result["drives"], args)
        except Exception as exc:
            kind = ("FATAL-HARNESS" if isinstance(exc, (LifecycleLeaseError, BootAdmissionError)) else
                    "UNMEASURED" if isinstance(exc, (FileNotFoundError, native_nvram.Unavailable, modal_alert.ModalUnmeasured, ocr.OcrUnmeasured,
                                                     nf.ObservationUnavailable)) else "FAIL")
            result["error"] = f"{type(exc).__name__}: {exc}"
            result["refusals"].append(f"{kind}: {result['error']}")
            result["exception_kind"] = kind
            if isinstance(exc, LifecycleLeaseError):
                result.update(classify_lease_refusal(runner, exc))
            if vnc is not None:
                with suppress(Exception):
                    nf.capture_evidence(vnc, artifacts, "terminal.png")
        finally:
            if vnc is not None:
                with suppress(Exception):
                    vnc.close()
            if runner is not None:
                runner.terminate()
                with suppress(Exception):
                    text = runner.report_log(result, refresh=True)
                    if text is not None:
                        (artifacts / "emulator.log").write_text(text)
                (artifacts / "wrapper.log").write_text(runner.wrapper_text())
            if monitor is not None:
                monitor.terminate()
                with suppress(Exception):
                    monitor.wait(timeout=10)
    # Keys and the bridge CA never stay in the artifacts (spike rule: fingerprints only).
    shutil.rmtree(state_dir, ignore_errors=True)
    shutil.rmtree(pki_dir, ignore_errors=True)
    result["private_dirs_removed"] = not state_dir.exists() and not pki_dir.exists()
    arms.append(score_user_state(user_before, tree_fingerprint(user_dir)))
    if result.get("source_sha256") and args.system is not None and \
            file_sha256(args.system.resolve()) != result["source_sha256"]:
        result["refusals"].append("FATAL-HARNESS: source disk changed")
    verdict = sx.lane_verdict(arms, result["refusals"])
    if result.get("exception_kind") == "FATAL-HARNESS" or any(r.startswith("FATAL-HARNESS") for r in result["refusals"]):
        verdict = "FATAL-HARNESS"
    elif result.get("exception_kind") == "FAIL" and verdict != "FAIL":
        verdict = "FAIL"
    trust = trust_label(args.bridge)
    result.update(verdict=verdict, trust=trust,
                  arms=[a.to_dict() for a in arms])
    if verdict == "PASS":
        shutil.rmtree(work, ignore_errors=True)
    nf.save_json(artifacts / "result.json", result)
    print(sx.verdict_line(verdict, browser=args.browser, bridge=args.bridge, trust=trust, arms=arms,
                          artifacts=str(artifacts),
                          extra=f"simplify={args.simplify} vm={(result.get('vm') or {}).get('label', 'vm-unmeasured')}"), flush=True)
    return 0 if verdict == "PASS" else 1 if verdict == "FAIL" else 4


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--browser", choices=sorted(BROWSERS), default="navigator")
    ap.add_argument("--bridge", choices=("on", "off"), default="on",
                    help="pin the sheepssl pref (--sheepssl on|off); the default flip never changes the arm")
    ap.add_argument("--public", choices=("on", "off"), default="on",
                    help="optional public extras (example.com, badssl.com); never required")
    ap.add_argument("--simplify", choices=("default", "on", "off"), default="default",
                    help="#47 (bridge on only): default = no pref, no env (the product default, on); "
                         "off = the per-Mac pref key on the command line, --sheepssl_simplify off; on = NS_SHEEPSSL_SIMPLIFY=1. "
                         "default/on add the simplified and View original arms, off the unsimplified arm")
    ap.add_argument("--system", type=Path, help=f"installed 9.2.2 disk (default: asset {DISK_ASSET})")
    ap.add_argument("--slot", type=int, default=5, choices=range(8),
                    help="slot (default 5; net-fetch uses 6, apps lanes 3)")
    ap.add_argument("--fixture-port", type=int, default=443, help=argparse.SUPPRESS)
    ap.add_argument("--artifact-dir", type=Path,
                    default=HERE / "artifacts" / time.strftime("sheepssl-922-%Y%m%d-%H%M%S"))
    ap.add_argument("--plan", action="store_true", help="print the arm plan for these options and exit")
    return ap


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.simplify != "default" and args.bridge != "on":
        parser.error(f"--simplify {args.simplify} needs --bridge on")
    if args.plan:
        print(json.dumps({"trust": trust_label(args.bridge),
                          "arms": plan_arms(args.bridge, args.public, args.simplify)}))
        return 0
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
