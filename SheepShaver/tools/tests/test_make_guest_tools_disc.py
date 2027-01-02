"""Contract tests for make-guest-tools-disc.py (SheepStation Guest Tools disc, #3719).

The content checks run anywhere. The image build needs hfsutils and is skipped (reported as
skipped, not passed) where hformat is missing, e.g. on a CI runner without the Brewfile.
"""
import copy
import hashlib
import importlib.util
import json
import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
_spec = importlib.util.spec_from_file_location("make_guest_tools_disc", HERE / "core/make-guest-tools-disc.py")
gt = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gt)

from sheeplib import media  # noqa: E402
sys.path.insert(0, str(HERE / "tests"))
import guest_apps_fixture  # noqa: E402

# A DER-shaped certificate: SEQUENCE { TBS SEQUENCE (300 bytes) , trailer }.
_TBS = b"\x30\x82\x01\x2c" + bytes(range(256)) + bytes(44)
_BODY = _TBS + b"\x30\x03\x02\x01\x00"
FAKE_CA = b"\x30\x82" + len(_BODY).to_bytes(2, "big") + _BODY
FINGERPRINTS_GOLDEN_SHA256 = "c52a58cdb17dce12da9dab7fd2944b13d9ca2968f7219ecec6dc346683b5b25b"
TZ_PST_GOLDEN_SHA256 = "8f863272dd7c959d2726a76f9fbd73a1a55bbf54896b878f734aac03c2d84f90"
TZ_BERLIN_GOLDEN_SHA256 = "2a213543921a9007a34ead1cf37a985a3885fc00d99d4b25afa4d5f1dc843c6b"
TZ_CEST_GOLDEN_SHA256 = "c3ff2745e015bbf82c145188cf2abd3c2914c5d301df1da3f45705db3678ae38"


def macbinary(ftype=b"APPL", creator=b"NSGT", rsrc=b"\0" * 256):
    """A minimal MacBinary I file (empty data fork) standing in for the Retro68 launcher."""
    name = b"InstallCertificate"
    head = bytearray(128)
    head[1] = len(name)
    head[2:2 + len(name)] = name
    head[65:69], head[69:73] = ftype, creator
    head[87:91] = len(rsrc).to_bytes(4, "big")
    head[122], head[123] = 129, 129  # MacBinary II, with the header CRC hfsutils checks
    crc = 0
    for byte in head[:124]:  # CRC-16/XMODEM
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    head[124:126] = crc.to_bytes(2, "big")
    pad = (-len(rsrc)) % 128
    return bytes(head) + rsrc + b"\0" * pad


MANIFEST = gt.load_manifest(gt.DEFAULT_MANIFEST)
CERT = next(c for c in MANIFEST["components"] if c["id"] == "secure-web-certificate")
WEB_STARTER = next(c for c in MANIFEST["components"] if c["id"] == "classic-web-starter")
SET_TZ = next(c for c in MANIFEST["components"] if c["id"] == "set-time-zone")
NET = next(c for c in MANIFEST["components"] if c["id"] == "network-check")
SHARED = next(c for c in MANIFEST["components"] if c["id"] == "shared-folder-helper")
DESKTOP_SETUP = next(c for c in MANIFEST["components"] if c["id"] == "desktop-setup")
SYS_REPORT = next(c for c in MANIFEST["components"] if c["id"] == "guest-system-report")
SYS_PRESET = next(c for c in MANIFEST["components"] if c["id"] == "system-preset")
CLASSIC_SW = next(c for c in MANIFEST["components"] if c["id"] == "get-classic-software")
SETTINGS_APP = next(c for c in MANIFEST["components"] if c["id"] == "sheepstation-settings")
DOCK_APP = next(c for c in MANIFEST["components"] if c["id"] == "sheepstation-dock")
AGENT_APP = next(c for c in MANIFEST["components"] if c["id"] == "guest-agent")
HOSTED_GL = next(c for c in MANIFEST["components"] if c["id"] == "hosted-opengl")

CLASSIC_WEB_URLS = (
    "http://10.0.2.2:4430/",
    "http://frogfind.com/",
    "http://68k.news/",
    "https://example.com/",
    "https://en.wikipedia.org/",
    "http://macintoshgarden.org/",
)


def source_text(name, component=CERT):
    entry = next(f for f in component["files"] if f["name"] == name)
    return (gt.DEFAULT_MANIFEST.parent / entry["source"]).read_text("ascii")


class LauncherContent(unittest.TestCase):
    def test_launchers_refresh_to_the_ca_route_in_plain_ascii(self):
        for name in ("Install in Netscape", "Install in Internet Explorer"):
            html = source_text(name)
            self.assertIn('<META HTTP-EQUIV="Refresh" CONTENT="1; URL=http://10.0.2.2:4430/sheepssl-ca.crt">', html)
            self.assertIn('HREF="http://10.0.2.2:4430/sheepssl-ca.crt"', html)  # manual fallback
            for tag in ("<SCRIPT", "<STYLE", "<IMG"):
                self.assertNotIn(tag, html.upper())

    def test_disc_ca_link_only_where_the_browser_can_import_it(self):
        # Both browser launchers fetch from the live bridge; the dead local .crt link is gone.
        netscape = source_text("Install in Netscape")
        ie = source_text("Install in Internet Explorer")
        self.assertIn('HREF="http://10.0.2.2:4430/sheepssl-ca.crt"', netscape)
        self.assertNotIn("SheepStation%20CA.crt", netscape)
        self.assertNotIn("SheepStation%20CA.crt", ie)

    def test_launcher_creators_name_the_browsers(self):
        # Read off the stock 9.2.2 disk: Navigator is MOSS, IE5 is MSIE.
        creators = {f["name"]: f["creator"] for f in CERT["files"]}
        self.assertEqual(creators["Install in Netscape"], "MOSS")
        self.assertEqual(creators["Install in Internet Explorer"], "MSIE")
        self.assertEqual(creators["Install Certificate"], "NSGT")

    def test_classic_web_starter_html_and_bookmarks_are_plain_classic_html(self):
        start = source_text("Start Page.html", WEB_STARTER)
        bookmarks = source_text("Bookmarks.html", WEB_STARTER)
        self.assertTrue(bookmarks.startswith("<!DOCTYPE NETSCAPE-Bookmark-file-1>"))
        for doc in (start, bookmarks):
            for tag in ("<SCRIPT", "<STYLE", "<IMG"):
                self.assertNotIn(tag, doc.upper())
            for url in CLASSIC_WEB_URLS:
                self.assertIn(url, doc)
        files = {f["name"]: f for f in WEB_STARTER["files"]}
        self.assertEqual((files["Start Page.html"]["type"], files["Start Page.html"]["creator"],
                          files["Start Page.html"]["line_endings"]), ("TEXT", "MOSS", "crlf"))
        self.assertEqual((files["Bookmarks.html"]["type"], files["Bookmarks.html"]["creator"],
                          files["Bookmarks.html"]["line_endings"]), ("TEXT", "MOSS", "crlf"))
        self.assertEqual((files["Read Me"]["type"], files["Read Me"]["creator"],
                          files["Read Me"]["line_endings"]), ("TEXT", "ttxt", "cr"))


class ReadMeContent(unittest.TestCase):
    def test_read_me_covers_install_password_finder_and_removal(self):
        text = source_text("Read Me")
        for needle in ("INSTALL", "certificate password", "Install Certificate",
                       "could not find the application program", "REMOVE", "Delete",
                       "not to the site itself", "Fingerprints"):
            self.assertIn(needle, text)

    def test_classic_web_starter_read_me_covers_opening_importing_and_reverting(self):
        text = source_text("Read Me", WEB_STARTER)
        for needle in ("Start Page.html", "Bookmarks.html", "Netscape Navigator 4.77",
                       "Internet Explorer 5", "Import", "Home Page", "REVERT"):
            self.assertIn(needle, text)

    def test_set_time_zone_read_me_covers_write_location_no_inits_and_revert(self):
        text = source_text("Read Me", SET_TZ)
        for needle in ("Host Time Zone", "WriteLocation", "zero INITs", "Date & Time"):
            self.assertIn(needle, text)

    def test_system_preset_read_me_covers_reversible_presets_and_credits(self):
        text = source_text("Read Me", SYS_PRESET)
        for needle in ("Multiple Users", "USB Printer Sharing", "Restore Snapshot",
                       "Extensions Manager", "DieHard", "macTron"):
            self.assertIn(needle, text)

    def test_get_classic_software_read_me_covers_one_click_cli_and_credits(self):
        text = source_text("Read Me", CLASSIC_SW)
        for needle in ("Devices -> Optical Drive -> Software Library...",
                       "SheepSSL off", "classic-software stage", "classic-software prepare",
                       "Choose Folder", "Lemke Software", "Panic", "Dirk Haase",
                       "Norman Franke", "Alexander Clauss", "Cameron Kaiser",
                       "Turlough O'Connor", "Gregory D. Landweber", "Internet Archive",
                       "http://macintoshgarden.org/"):
            self.assertIn(needle, text)

    def test_fingerprints_file_names_both_browsers_and_the_missing_case(self):
        sha1, md5 = gt.fingerprints(FAKE_CA)
        text = gt.fingerprints_text(FAKE_CA).decode("ascii")
        self.assertNotIn("\n", text)  # classic Mac line endings
        self.assertIn(sha1, text)
        self.assertIn(md5, text)
        self.assertIn("insert Guest Tools again", gt.fingerprints_text(b"").decode())
        # Golden bytes shared with guest_tools.rs (fingerprints_text_matches_the_disc_builder).
        self.assertEqual(hashlib.sha256(gt.fingerprints_text(FAKE_CA)).hexdigest(),
                         FINGERPRINTS_GOLDEN_SHA256)

    def test_top_read_me_lists_every_component_from_the_manifest(self):
        text = gt.top_read_me(MANIFEST).decode("ascii")
        self.assertNotIn("\n", text)
        self.assertIn('Double-click "SheepStation Setup"', text)
        for c in MANIFEST["components"]:
            self.assertIn(c["folder"], text)
            self.assertIn(f"version {c['version']}", text)
        self.assertIn(f"disc version {MANIFEST['disc_version']}", text)
        no_wiz = dict(MANIFEST)
        no_wiz.pop("wizard", None)
        self.assertNotIn("SheepStation Setup", gt.top_read_me(no_wiz).decode("ascii"))

    def test_ie_fingerprint_is_sha1_of_the_tbs_and_navigator_md5_of_the_der(self):
        # As the browsers display them (measured on 9.2.2, r5).
        ie, nav = gt.fingerprints(FAKE_CA)
        self.assertEqual(ie.replace(":", ""), hashlib.sha1(_TBS).hexdigest().upper())
        self.assertEqual(nav.replace(":", ""), hashlib.md5(FAKE_CA).hexdigest().upper())

    def test_fingerprint_format(self):
        sha1, md5 = gt.fingerprints(FAKE_CA)
        self.assertEqual(len(sha1.split(":")), 20)
        self.assertEqual(len(md5.split(":")), 16)
        self.assertEqual(sha1, sha1.upper())


def two_components(tmp):
    """A manifest with two dummy components (static + host + artifact), for assembly tests."""
    (tmp / "a").mkdir()
    (tmp / "a" / "readme.txt").write_text("Alpha\nline two\n")
    (tmp / "b").mkdir()
    (tmp / "b" / "data.bin").write_bytes(b"\x00\x01\n\x02")
    m = {
        "schema": gt.SCHEMA, "disc_version": 3, "volume_name": "Test Guest Tools",
        "components": [
            {"id": "alpha", "name": "Alpha", "version": 2, "description": "First dummy.",
             "folder": "Alpha Tool",
             "files": [{"name": "Read Me", "source": "a/readme.txt", "type": "TEXT", "creator": "ttxt"},
                       {"name": "Program", "artifact": "install-certificate",
                        "type": "APPL", "creator": "NSGT"}]},
            {"id": "beta", "name": "Beta", "version": 1, "description": "Second dummy.",
             "folder": "Beta Tool", "applies_when": "sheepssl-on", "not_applicable_note": "Off.",
             "files": [{"name": "Data", "source": "b/data.bin", "line_endings": "binary",
                        "type": "BINA", "creator": "????"},
                       {"name": "Cert", "host": "sheepssl-ca-der", "reserve_bytes": 4096,
                        "type": "BINA", "creator": "????"}]},
        ]}
    path = tmp / "guest-tools.json"
    path.write_text(json.dumps(m))
    return path, m


class Manifest(unittest.TestCase):
    def test_shipped_manifest_is_valid_and_names_fit_hfs(self):
        self.assertEqual(MANIFEST["schema"], "sheepstation-guest-tools/1")
        self.assertEqual(MANIFEST["disc_version"], 21)
        self.assertEqual(SETTINGS_APP["folder"], "SheepStation Settings")
        self.assertEqual(SETTINGS_APP["wizard_order"], 65)
        self.assertEqual(SETTINGS_APP["wizard_entry"], "SheepStation Settings")
        self.assertEqual(DOCK_APP["folder"], "SheepStation Dock")
        self.assertEqual(DOCK_APP["wizard_order"], 70)
        self.assertIs(DOCK_APP["wizard_default"], False)
        self.assertEqual(DOCK_APP["wizard_entry"], "SheepStation Dock")
        self.assertEqual(DOCK_APP["wizard_mode"], "interactive")
        self.assertEqual(AGENT_APP["folder"], "SheepStation Agent")
        self.assertEqual(AGENT_APP["wizard_order"], 72)
        self.assertIs(AGENT_APP["wizard_default"], False)
        self.assertEqual(AGENT_APP["wizard_entry"], "Setup Agent")
        self.assertEqual(AGENT_APP["wizard_mode"], "run")
        agent_files = {f["name"]: f for f in AGENT_APP["files"]}
        self.assertEqual(agent_files["Setup Agent"]["artifact"], "setup-agent")
        self.assertEqual(agent_files["Setup Agent"]["creator"], "NSGT")
        self.assertEqual(agent_files["SheepStation Agent"]["artifact"], "sheepstation-agent")
        self.assertEqual(agent_files["SheepStation Agent"]["creator"], "NSGA")
        self.assertEqual(HOSTED_GL["folder"], "Hosted OpenGL")
        self.assertEqual(HOSTED_GL["wizard_order"], 75)
        self.assertIs(HOSTED_GL["wizard_default"], False)
        self.assertEqual(HOSTED_GL["wizard_entry"], "Install Hosted OpenGL")
        self.assertEqual(HOSTED_GL["wizard_mode"], "run")
        self.assertEqual(HOSTED_GL["applies_when"], "hosted-opengl-display")
        self.assertIn("Isaac Braud", HOSTED_GL["description"])
        self.assertIn("SheepRazor 0.2.2", HOSTED_GL["description"])
        self.assertIn("GPL-2.0-or-later", HOSTED_GL["description"])
        gl_files = {f["name"]: f for f in HOSTED_GL["files"]}
        self.assertEqual(gl_files["Install Hosted OpenGL"]["artifact"], "install-hosted-opengl")
        self.assertEqual(gl_files["Restore Apple OpenGL"]["artifact"], "restore-apple-opengl")
        standalone_gl = gt.load_manifest(gt.DEFAULT_MANIFEST.with_name("hosted-opengl-setup.json"))
        self.assertEqual(standalone_gl["volume_name"], "Hosted OpenGL Setup")
        self.assertIn("Isaac Braud", standalone_gl["components"][0]["description"])
        self.assertEqual(MANIFEST["volume_name"], "SheepStation")
        self.assertEqual(MANIFEST["wizard"], {
            "name": "SheepStation Setup",
            "artifact": "setup-guest-tools",
            "type": "APPL",
            "creator": "NSGT",
        })
        self.assertEqual(CERT["folder"], "Secure Web Certificate")
        self.assertEqual(CERT["wizard_order"], 10)
        self.assertIs(CERT["wizard_default"], True)
        self.assertEqual(CERT["wizard_entry"], "Install Certificate")
        self.assertEqual(CERT["wizard_mode"], "interactive")
        self.assertEqual(WEB_STARTER["folder"], "Classic Web Starter")
        self.assertEqual(WEB_STARTER["version"], 4)
        for key in gt.WIZARD_FIELDS:
            self.assertNotIn(key, WEB_STARTER)
        self.assertEqual(SET_TZ["folder"], "Set Time Zone")
        self.assertEqual(SET_TZ["version"], 2)
        self.assertEqual(SET_TZ["wizard_order"], 20)
        self.assertIs(SET_TZ["wizard_default"], True)
        self.assertEqual(SET_TZ["wizard_entry"], "Set Time Zone")
        self.assertEqual(SET_TZ["wizard_mode"], "run")
        tz_files = {f["name"]: f for f in SET_TZ["files"]}
        self.assertEqual(tz_files["Set Time Zone"]["artifact"], "set-time-zone")
        self.assertEqual((tz_files["Set Time Zone"]["type"], tz_files["Set Time Zone"]["creator"]),
                         ("APPL", "NSGT"))
        self.assertNotIn("Host Time Zone", tz_files)
        for comp in MANIFEST["components"]:
            for entry in comp["files"]:
                self.assertNotIn("host", entry)

        self.assertEqual(NET["folder"], "Network Check")
        self.assertEqual(NET["wizard_order"], 30)
        self.assertIs(NET["wizard_default"], True)
        self.assertEqual(NET["wizard_entry"], "Network Check")
        self.assertEqual(NET["wizard_mode"], "interactive")
        net_readme = next(f for f in NET["files"] if f["name"] == "Read Me")
        net_text = (gt.DEFAULT_MANIFEST.parent / net_readme["source"]).read_text("ascii")
        self.assertIn("10.0.2.2:4430", net_text)
        self.assertIn("TCP/IP", net_text)

        self.assertEqual(SHARED["folder"], "Shared Folder Helper")
        self.assertEqual(SHARED["wizard_order"], 40)
        self.assertIs(SHARED["wizard_default"], True)
        self.assertEqual(SHARED["wizard_entry"], "Shared Folder Helper")
        self.assertEqual(SHARED["wizard_mode"], "run")
        shared_readme = next(f for f in SHARED["files"] if f["name"] == "Read Me")
        text = (gt.DEFAULT_MANIFEST.parent / shared_readme["source"]).read_text("ascii")
        self.assertIn("Shared Folders", text)
        self.assertIn("Apple Menu Items", text)

        self.assertEqual(SYS_REPORT["name"], "Guest System Report")
        self.assertEqual(SYS_REPORT["version"], 4)
        self.assertEqual(SYS_REPORT["folder"], "Guest System Report")
        self.assertEqual(SYS_REPORT["wizard_order"], 50)
        self.assertIs(SYS_REPORT["wizard_default"], False)
        self.assertEqual(SYS_REPORT["wizard_entry"], "Guest System Report")
        self.assertEqual(SYS_REPORT["wizard_mode"], "run")
        files_by_name = {f["name"]: f for f in SYS_REPORT["files"]}
        self.assertEqual(files_by_name["Guest System Report"]["artifact"], "guest-system-report")
        self.assertEqual(files_by_name["Guest System Report"]["type"], "APPL")
        self.assertEqual(files_by_name["Guest System Report"]["creator"], "NSGT")
        self.assertEqual(files_by_name["Read Me"]["type"], "TEXT")
        self.assertEqual(files_by_name["Read Me"]["creator"], "ttxt")
        self.assertEqual(files_by_name["Read Me"]["line_endings"], "cr")

        self.assertEqual(SYS_PRESET["name"], "System Preset")
        self.assertEqual(SYS_PRESET["version"], 3)
        self.assertEqual(SYS_PRESET["folder"], "System Preset")
        self.assertEqual(SYS_PRESET["wizard_order"], 55)
        self.assertIs(SYS_PRESET["wizard_default"], False)
        self.assertEqual(SYS_PRESET["wizard_entry"], "System Preset")
        self.assertEqual(SYS_PRESET["wizard_mode"], "run")
        self.assertLessEqual(len(SYS_PRESET["description"]), gt.WIZARD_SUMMARY_MAX)
        preset_files = {f["name"]: f for f in SYS_PRESET["files"]}
        self.assertEqual(preset_files["System Preset"]["artifact"], "system-preset")
        self.assertEqual(preset_files["System Preset"]["type"], "APPL")
        self.assertEqual(preset_files["System Preset"]["creator"], "NSGT")
        self.assertEqual(preset_files["Read Me"]["type"], "TEXT")
        self.assertEqual(preset_files["Read Me"]["creator"], "ttxt")
        self.assertEqual(preset_files["Read Me"]["line_endings"], "cr")

        self.assertEqual(DESKTOP_SETUP["name"], "Desktop Setup")
        self.assertEqual(DESKTOP_SETUP["version"], 2)
        self.assertEqual(DESKTOP_SETUP["folder"], "Desktop Setup")
        self.assertEqual(DESKTOP_SETUP["wizard_order"], 45)
        self.assertIs(DESKTOP_SETUP["wizard_default"], False)
        self.assertEqual(DESKTOP_SETUP["wizard_entry"], "Desktop Setup")
        self.assertEqual(DESKTOP_SETUP["wizard_mode"], "interactive")
        self.assertLessEqual(len(DESKTOP_SETUP["description"]), gt.WIZARD_SUMMARY_MAX)
        desktop_files = {f["name"]: f for f in DESKTOP_SETUP["files"]}
        self.assertEqual(desktop_files["Desktop Setup"]["artifact"], "desktop-setup")
        self.assertEqual(desktop_files["Desktop Setup"]["type"], "APPL")
        self.assertEqual(desktop_files["Desktop Setup"]["creator"], "NSGT")
        for jpg in (
            "SheepStation Daylight.jpg",
            "SheepStation Arrival.jpg",
            "SheepStation Pale Moon.jpg",
            "SheepStation Silicon.jpg",
        ):
            self.assertEqual(desktop_files[jpg]["type"], "JPEG")
            self.assertEqual(desktop_files[jpg]["creator"], "ogle")
            self.assertEqual(desktop_files[jpg]["line_endings"], "binary")

        index_text = gt.wizard_index(MANIFEST).decode("ascii")
        for component in MANIFEST["components"]:
            if "wizard_order" in component:
                text = component["wizard_summary"]
                self.assertIn("|" + text + "\r", index_text)
                self.assertLessEqual(len(text), gt.WIZARD_SUMMARY_MAX)
        self.assertIn("ITEM|10|1|interactive|secure-web-certificate|", index_text)
        self.assertIn("ITEM|20|1|run|set-time-zone|Set Time Zone|Set Time Zone|Set Time Zone|-|",
                      index_text)
        self.assertIn("ITEM|30|1|interactive|network-check|", index_text)
        self.assertIn("ITEM|40|1|run|shared-folder-helper|", index_text)
        self.assertIn("ITEM|45|0|interactive|desktop-setup|", index_text)
        self.assertIn("ITEM|50|0|run|guest-system-report|", index_text)
        self.assertIn("ITEM|55|0|run|system-preset|", index_text)
        self.assertIn("ITEM|60|0|run|get-classic-software|", index_text)
        self.assertIn("ITEM|70|0|interactive|sheepstation-dock|", index_text)
        self.assertIn(
            "ITEM|75|0|run|hosted-opengl|Hosted OpenGL Preview|Hosted OpenGL|"
            "Install Hosted OpenGL|hosted-opengl-display|",
            index_text,
        )
        self.assertNotIn("classic-web-starter", index_text)

    def test_sheepstation_dock_read_me_and_tools_digest_golden(self):
        text = source_text("Read Me", DOCK_APP)
        for needle in ("Startup Items", "never modifies Startup Items", "Apple Menu Items",
                       "SheepStation Settings", "Install..."):
            self.assertIn(needle, text)
        self.assertNotIn("\u2014", text)
        # Golden SHA-256 shared with guest_tools.rs tools_digest_is_deterministic_and_detects_upgrades.
        m10 = {
            "schema": gt.SCHEMA,
            "disc_version": 10,
            "components": [{"id": "alpha", "version": 1}],
        }
        self.assertEqual(
            gt.compute_tools_digest(m10),
            hashlib.sha256(
                b'{"artifacts":{},"components":{"alpha":1},"disc_version":10,"schema":"sheepstation-guest-tools/1"}'
            ).hexdigest(),
        )

    def test_guest_system_report_read_me_and_plan(self):
        text = source_text("Read Me", SYS_REPORT)
        for needle in ("read-only", "SheepStation System Report.txt", "Desktop",
                       "Open Transport", "Trash"):
            self.assertIn(needle, text)
        prog = Path(tempfile.mkdtemp(prefix="ns-gt-sysreport-"))
        self.addCleanup(shutil.rmtree, prog, True)
        cert_bin = prog / "InstallCertificate.bin"
        report_bin = prog / "GuestSystemReport.bin"
        cert_bin.write_bytes(macbinary())
        report_bin.write_bytes(macbinary())
        plan = gt.plan_files(
            MANIFEST,
            gt.DEFAULT_MANIFEST.parent,
            {"install-certificate": cert_bin, "guest-system-report": report_bin},
            "omit",
            None,
        )
        by_key = {(folder, name): (kind, data, ftype, creator)
                  for folder, name, kind, data, ftype, creator in plan}
        self.assertIn(("Guest System Report", "Guest System Report"), by_key)
        self.assertEqual(by_key[("Guest System Report", "Guest System Report")][0], "macbinary")
        self.assertEqual(by_key[("Guest System Report", "Guest System Report")][2:], ("APPL", "NSGT"))
        readme_entry = by_key[("Guest System Report", "Read Me")]
        self.assertEqual(readme_entry[2:], ("TEXT", "ttxt"))
        self.assertNotIn(b"\n", readme_entry[1])
        self.assertIn(b"\r", readme_entry[1])
        self.assertIn(
            b"ITEM|50|0|run|guest-system-report|Guest System Report|Guest System Report|"
            b"Guest System Report|-|",
            by_key[("", "Guest Tools Index")][1],
        )

    def test_invalid_manifests_are_refused(self):
        def bad(mutate, needle):
            m = json.loads(gt.DEFAULT_MANIFEST.read_text())
            mutate(m)
            with self.assertRaises(gt.ManifestError) as cm:
                gt.validate_manifest(m)
            self.assertIn(needle, str(cm.exception))
        bad(lambda m: m.update(schema="x/2"), "schema")
        bad(lambda m: m.update(disc_version=0), "disc_version")
        # Older launchers still append summaries to compact checkbox labels.
        old = copy.deepcopy(MANIFEST)
        old["disc_version"] = 9
        for item in old["components"]:
            if "wizard_summary" in item:
                item["wizard_summary"] = "x" * 48
        gt.validate_manifest(old)
        old["components"][0]["wizard_summary"] += "x"
        with self.assertRaisesRegex(gt.ManifestError, "wizard_summary"):
            gt.validate_manifest(old)
        old["disc_version"] = 10
        gt.validate_manifest(old)
        for text in ("", "one|two", "bad\rrow", "x"*(gt.WIZARD_SUMMARY_MAX+1), 3):
            bad(lambda m: m["components"][0].update(wizard_summary=text), "wizard_summary")
        bad(lambda m: m["components"].append(dict(m["components"][0])), "duplicate component")
        bad(lambda m: m["components"][0].update(folder="x" * 32), "31")
        bad(lambda m: m["components"][0].update(folder="a:b"), "':'")
        bad(lambda m: m["components"][0].update(folder="read me"), "already used")
        bad(lambda m: m["components"][0].update(folder="guest tools index"), "already used")
        bad(lambda m: m["components"][0].update(version="1"), "version")
        bad(lambda m: m["components"][0].update(applies_when="moon"), "applies_when")
        bad(lambda m: m["components"][0]["files"].append(
            {"name": "Cert", "host": "key", "reserve_bytes": 1024, "type": "BINA", "creator": "????"}
        ), "host generator")
        bad(lambda m: m["components"][0]["files"].append(
            {"name": "Cert", "host": "sheepssl-ca-der", "reserve_bytes": 0, "type": "BINA", "creator": "????"}
        ), "reserve_bytes")
        bad(lambda m: m["components"][0]["files"][1].update(source="../x"), "beside the manifest")
        bad(lambda m: m["components"][0]["files"][1].update(artifact="x"), "exactly one")
        bad(lambda m: m["components"][0]["files"][1].update(type="TXT"), "4 characters")
        bad(lambda m: m["components"][0].pop("wizard_mode"), "wizard metadata requires all 4")
        bad(lambda m: m["components"][0].update(wizard_order=0), "wizard_order")
        bad(lambda m: m["components"][0].update(wizard_order=True), "wizard_order")
        bad(lambda m: m["components"][0].update(wizard_default="yes"), "wizard_default")
        bad(lambda m: m["components"][0].update(wizard_entry="Missing File"), "wizard_entry")
        bad(lambda m: m["components"][0].update(wizard_mode="auto"), "wizard_mode")
        bad(lambda m: m["components"][0].update(name="Bad|Name"), "'|'")
        bad(lambda m: m.update(wizard={"name": "Read Me", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"}), "already used")
        bad(lambda m: m.update(wizard={"name": "Guest Tools Index", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"}), "already used")
        bad(lambda m: m.update(wizard={"name": "Secure Web Certificate", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"}), "already used")
        bad(lambda m: m.update(wizard={"name": "Setup Guest Tools", "artifact": "", "type": "APPL", "creator": "NSGT"}), "artifact")
        bad(lambda m: m.update(wizard={"name": "Setup Guest Tools", "artifact": "setup-guest-tools", "type": "APP", "creator": "NSGT"}), "4 characters")
        bad(lambda m: m["components"][0]["files"][0].update(type="shlb"), "never bundle shlb or OpenGLLibrary")
        bad(lambda m: m["components"][0]["files"][0].update(name="OpenGLLibrary"), "never bundle shlb or OpenGLLibrary")

    def test_wizard_capacity_and_legacy_fallback(self):
        manifest = copy.deepcopy(MANIFEST)
        first = manifest["components"][0]
        del first["wizard_summary"]
        first["description"] = "Long text " * 20
        for version, limit in ((9, 48), (10, 120)):
            manifest["disc_version"] = version
            rows = gt.wizard_index(manifest).decode("ascii").splitlines()
            row = next(r for r in rows if f"|{first['id']}|" in r)
            self.assertEqual(row.split("|")[-1], gt._sanitize_summary(first["description"], limit))
        count = sum("wizard_entry" in c for c in manifest["components"])
        self.assertLessEqual(count, gt.WIZARD_MAX_ITEMS)
        for i in range(count, gt.WIZARD_MAX_ITEMS):
            manifest["components"].append(dict(first, id=f"test-{i}", folder=f"Test {i}", wizard_order=100+i))
        gt.validate_manifest(manifest)
        manifest["components"].append(dict(first, id="test-over", folder="Test Over", wizard_order=500))
        with self.assertRaisesRegex(gt.ManifestError, f"at most {gt.WIZARD_MAX_ITEMS}"):
            gt.validate_manifest(manifest)

    def test_wizard_index_generation_sorting_and_sanitization(self):
        m = {
            "schema": gt.SCHEMA,
            "disc_version": 5,
            "volume_name": "Test Guest Tools",
            "wizard": {"name": "Setup Guest Tools", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"},
            "components": [
                {
                    "id": "z-last", "name": "Z Tool", "version": 1, "folder": "Z Tool",
                    "description": "Line one\nLine two | with pipes " + ("word " * 30),
                    "wizard_order": 20, "wizard_default": False, "wizard_entry": "Run Z", "wizard_mode": "run",
                    "files": [{"name": "Run Z", "artifact": "set-time-zone", "type": "APPL", "creator": "NSGT"}],
                },
                {
                    "id": "b-tie", "name": "B Tie", "version": 1, "folder": "B Tie",
                    "description": "Second alphabetically at order 10.",
                    "wizard_order": 10, "wizard_default": True, "wizard_entry": "Run B", "wizard_mode": "interactive",
                    "files": [{"name": "Run B", "artifact": "install-certificate", "type": "APPL", "creator": "NSGT"}],
                },
                {
                    "id": "a-tie", "name": "A Tie", "version": 1, "folder": "A Tie",
                    "description": "First alphabetically at order 10.",
                    "applies_when": "sheepssl-on", "not_applicable_note": "Off.",
                    "wizard_order": 10, "wizard_default": False, "wizard_entry": "Run A", "wizard_mode": "run",
                    "files": [{"name": "Run A", "artifact": "network-check", "type": "APPL", "creator": "NSGT"}],
                },
                {
                    "id": "standalone", "name": "Standalone", "version": 1, "folder": "Standalone",
                    "description": "Not in wizard.",
                    "files": [{"name": "Read Me", "source": "s.txt", "type": "TEXT", "creator": "ttxt"}],
                },
            ],
        }
        gt.validate_manifest(m)
        raw = gt.wizard_index(m)
        text = raw.decode("ascii")
        self.assertNotIn("\n", text)
        self.assertTrue(text.endswith("\r"))
        lines = text.rstrip("\r").split("\r")
        self.assertEqual(lines[0], "SHEEPSTATION-WIZARD/1")
        self.assertEqual(lines[1], "DISC_VERSION=5")
        self.assertEqual(lines[2], f"TOOLS_DIGEST={gt.compute_tools_digest(m)}")
        self.assertEqual(len(lines), 6)  # header + version + digest + 3 wizard components (standalone omitted)
        items = [line.split("|") for line in lines[3:]]
        self.assertEqual([item[4] for item in items], ["a-tie", "b-tie", "z-last"])
        self.assertEqual(items[0], [
            "ITEM", "10", "0", "run", "a-tie", "A Tie", "A Tie", "Run A", "sheepssl-on",
            "First alphabetically at order 10.",
        ])
        self.assertEqual(items[1][2], "1")
        self.assertEqual(items[1][8], "-")
        self.assertEqual(len(items[2]), 10)
        self.assertLessEqual(len(items[2][9]), 120)
        self.assertTrue(items[2][9].endswith("..."))
        self.assertNotIn("|", items[2][9])

    def test_host_timezone_golden_bytes_and_sanitization(self):
        pst = gt.timezone_text(-28800, False, "PST")
        cest = gt.timezone_text(7200, True, "CEST")
        self.assertEqual(pst, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=-28800\rDST=0\rTZ_NAME=PST\r")
        self.assertEqual(cest, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=7200\rDST=1\rTZ_NAME=CEST\r")
        self.assertEqual(hashlib.sha256(pst).hexdigest(), TZ_PST_GOLDEN_SHA256)
        self.assertEqual(hashlib.sha256(cest).hexdigest(), TZ_CEST_GOLDEN_SHA256)
        self.assertEqual(
            gt.timezone_text(0, False, "\r\n\x80 "),
            b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=0\rDST=0\rTZ_NAME=UTC\r",
        )
        berlin = gt.timezone_text(3600, False, "CET", (189000, 48120))
        self.assertEqual(berlin, b"SHEEPSTATION-TIMEZONE/1\rGMT_OFFSET_SECONDS=3600\rDST=0\r"
                                 b"TZ_NAME=CET\rLATITUDE_SECONDS=189000\rLONGITUDE_SECONDS=48120\r")
        self.assertEqual(hashlib.sha256(berlin).hexdigest(), TZ_BERLIN_GOLDEN_SHA256)

    def test_zone_coordinates(self):
        # Same table and cases as zone_coordinates_match_the_disc_builder in guest_tools.rs.
        tab = ("# comment\nDE\t+5230+01322\tEurope/Berlin\tmost of Germany\n"
               "US\t+404251-0740023\tAmerica/New_York\tEastern\nIN\t+2232+08822\tAsia/Kolkata\n"
               "AQ\t-720041+0023206\tAntarctica/Troll\tTroll\n"
               "XX\t+5230+0132200\tBad/Mixed\nXX\t+5260+01322\tBad/Minute\n"
               "XX\t+9001+00000\tBad/Latitude\nXX\t+0000+18001\tBad/Longitude\n"
               "XX\t5230+01322\tBad/Sign\nXX\t+52\u06630+01322\tBad/Digit\nXX\tBad/Short\n")
        zi = "# version\nZ Europe/Berlin 1 - CET\nL Asia/Kolkata Asia/Calcutta\nL Etc/UTC UTC\n"
        for zone, expected in {
            "Europe/Berlin": (189000, 48120),
            "America/New_York": (146571, -266423),
            "Antarctica/Troll": (-259241, 9126),
            "Asia/Calcutta": (81120, 318120),
            **dict.fromkeys(("UTC", "Etc/UTC", "Mars/Olympus", "", "Bad/Mixed", "Bad/Minute",
                             "Bad/Latitude", "Bad/Longitude", "Bad/Sign", "Bad/Digit",
                             "Bad/Short")),
        }.items():
            with self.subTest(zone):
                self.assertEqual(gt.zone_coordinates(zone, tab, zi), expected)

        tmp = Path(tempfile.mkdtemp(prefix="ns-gt-zone-"))
        self.addCleanup(shutil.rmtree, tmp, True)
        link = tmp / "localtime"
        self.assertIsNone(gt.localtime_coordinates(link))  # no link
        link.symlink_to("zoneinfo/Europe/Berlin")
        self.assertIsNone(gt.localtime_coordinates(link))  # no zone.tab
        (tmp / "zoneinfo").mkdir()
        (tmp / "zoneinfo" / "zone.tab").write_text(tab, encoding="utf-8")
        # No tzdata.zi is needed.
        for target, expected in {
            "zoneinfo/Europe/Berlin": (189000, 48120),
            "zoneinfo//Europe/Berlin": (189000, 48120),
            "zoneinfo/./Europe/Berlin": (189000, 48120),
            "./zoneinfo/Europe//Berlin/": (189000, 48120),
            "zoneinfo/Europe/../Europe/Berlin": None,
            "zoneinfo/": None,
            "elsewhere/Europe/Berlin": None,
        }.items():
            with self.subTest(target):
                link.unlink()
                link.symlink_to(target)
                self.assertEqual(gt.localtime_coordinates(link), expected)

    def test_plan_follows_the_manifest_and_template_reserves_host_files(self):
        tmp = Path(tempfile.mkdtemp(prefix="ns-gt-plan-"))
        self.addCleanup(shutil.rmtree, tmp, True)
        path, m = two_components(tmp)
        prog = tmp / "p.bin"
        prog.write_bytes(macbinary())
        plan = gt.plan_files(m, tmp, {"install-certificate": prog}, "template", None)
        self.assertEqual([(f, n) for f, n, *_ in plan],
                         [("", "Read Me"), ("Alpha Tool", "Read Me"), ("Alpha Tool", "Program"),
                          ("Beta Tool", "Data"), ("Beta Tool", "Cert")])
        self.assertEqual(plan[1][3], b"Alpha\rline two\r")  # cr line endings by default
        self.assertEqual(plan[3][3], b"\x00\x01\n\x02")      # binary left alone
        self.assertEqual(plan[4][3], bytes(4096))              # zero placeholder
        filled = gt.plan_files(m, tmp, {}, "fill", FAKE_CA)
        self.assertEqual(filled[-1][3], FAKE_CA)
        self.assertNotIn("Program", [n for _f, n, *_ in filled])  # artifact not given: left off


class Build(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="ns-gt-test-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def test_missing_ca_is_refused_unless_without_ca(self):
        m_path, _ = two_components(self.tmp)
        with self.assertRaises(SystemExit) as cm:
            gt.main(["--manifest", str(m_path), "--out", str(self.tmp / "x.img"),
                     "--without-launcher", "--state-dir", str(self.tmp / "none")])
        self.assertIn("no CA", str(cm.exception))
        self.assertFalse((self.tmp / "x.img").exists())

    def test_non_der_ca_is_refused(self):
        m_path, _ = two_components(self.tmp)
        bad = self.tmp / "ca.der"
        bad.write_bytes(b"-----BEGIN CERTIFICATE-----")
        with self.assertRaises(SystemExit):
            gt.main(["--manifest", str(m_path), "--out", str(self.tmp / "x.img"),
                     "--without-launcher", "--ca", str(bad)])

    def test_launcher_choice_is_required_and_checked(self):
        ca = self.tmp / "ca.der"
        ca.write_bytes(FAKE_CA)
        with self.assertRaises(SystemExit):  # neither --launcher nor --without-launcher
            gt.main(["--out", str(self.tmp / "x.img"), "--ca", str(ca)])
        wrong = self.tmp / "wrong.bin"
        wrong.write_bytes(macbinary(creator=b"MSIE"))
        with self.assertRaises(SystemExit) as cm:
            gt.main(["--out", str(self.tmp / "x.img"), "--ca", str(ca), "--launcher", str(wrong)])
        self.assertIn("not a MacBinary APPL/NSGT", str(cm.exception))
        self.assertFalse((self.tmp / "x.img").exists())

    def test_invalid_launcher_still_fails_when_hfsutils_is_absent(self):
        ca = self.tmp / "ca.der"
        ca.write_bytes(FAKE_CA)
        wrong = self.tmp / "wrong.bin"
        wrong.write_bytes(macbinary(creator=b"MSIE"))
        with mock.patch("shutil.which", return_value=None):
            with self.assertRaises(SystemExit) as cm:
                gt.main(["--out", str(self.tmp / "x.img"), "--ca", str(ca), "--launcher", str(wrong)])
        self.assertIn("not a MacBinary APPL/NSGT", str(cm.exception))
        self.assertFalse((self.tmp / "x.img").exists())

    def test_default_state_dir_follows_the_bridge_rule(self):
        old = os.environ.pop("NS_SHEEPSSL_DIR", None)
        try:
            self.assertTrue(str(gt.default_state_dir()).endswith(
                "Library/Application Support/SheepStation/sheepssl"))
            os.environ["NS_SHEEPSSL_DIR"] = "/tmp/elsewhere"
            self.assertEqual(gt.default_state_dir(), Path("/tmp/elsewhere"))
        finally:
            os.environ.pop("NS_SHEEPSSL_DIR", None)
            if old is not None:
                os.environ["NS_SHEEPSSL_DIR"] = old

    def test_release_identity_ignores_only_dates_and_crc(self):
        key = "guest-system-report"
        raw = macbinary(rsrc=b"report")
        dated = bytearray(raw)
        dated[91:99] = bytes.fromhex("e74af06fe74af06f")  # RC2 GuestSystemReport
        with self.assertRaisesRegex(SystemExit, "header CRC"):
            gt.release_macbinary(key, bytes(dated))
        dated[124:126] = gt._macbinary_crc16(dated[:124]).to_bytes(2, "big")
        self.assertEqual(gt.release_macbinary(key, raw), dated)
        self.assertEqual(gt.release_macbinary(key, bytes(dated)), dated)

        def digest(data):
            artifact = gt.sha256_hex(gt.release_macbinary(key, data))
            return gt.compute_tools_digest(MANIFEST, {key: artifact})

        self.assertNotEqual(digest(raw), digest(macbinary(rsrc=b"Report")))
        self.assertNotEqual(digest(raw), digest(macbinary(creator=b"TEST", rsrc=b"report")))

    def test_reviewed_forks_ignore_dates_but_detect_wrong_program_and_changed_bytes(self):
        key = "guest-system-report"
        pins = gt.release_forks()
        self.assertIn(key, pins)
        self.assertNotEqual(pins[key], pins["network-check"])
        raw = bytearray(macbinary(rsrc=b"report"))
        raw[83:87] = (3).to_bytes(4, "big")
        raw[128:128] = b"app" + bytes(125)
        pins[key] = gt.fork_hashes(b"app", b"report")
        with mock.patch.object(gt, "release_forks", return_value=pins):
            raw[94] ^= 1
            gt.check_release_inputs({key: raw})
            for offset in (128, 256):
                changed = raw.copy()
                changed[offset] ^= 1
                with self.assertRaisesRegex(SystemExit, "fork mismatch for guest-system-report"):
                    gt.check_release_inputs({key: changed})
            with self.assertRaisesRegex(SystemExit, "fork mismatch for network-check"):
                gt.check_release_inputs({"network-check": raw})

    def test_release_override_rejected_before_staging(self):
        for key in gt.known_artifacts(MANIFEST):
            (self.tmp / gt.ARTIFACT_FILENAMES[key]).write_bytes(macbinary())
        changed = self.tmp / "changed.bin"
        changed.write_bytes(macbinary(rsrc=b"!" + bytes(255)))
        pins = {k: gt.fork_hashes(b"", bytes(256)) for k in gt.ARTIFACT_FILENAMES}
        bundle = self.tmp / "bundle"
        with mock.patch.object(gt, "release_forks", return_value=pins):
            with self.assertRaisesRegex(SystemExit, "fork mismatch for guest-system-report"):
                gt.main(["--release-bundle", "--artifact-dir", str(self.tmp),
                         "--artifact", f"guest-system-report={changed}", "--bundle-dir", str(bundle)])
        self.assertFalse(bundle.exists())

    def test_a_test_build_of_the_agent_never_gets_on_a_disc(self):
        marker = gt.TEST_BUILD_MARKER.decode()
        source = (gt.LAUNCHER_NOTICE.parent / "sheepstation_agent.c").read_text()
        guarded = source[source.index("#ifdef NS_GUEST_AGENT_TEST_VERB\n/*"):]
        self.assertIn(marker, guarded[:guarded.index("#endif")])
        self.assertEqual(source.count(marker), 1)

        for key in gt.known_artifacts(MANIFEST):
            name = gt.ARTIFACT_FILENAMES[key]
            data = bytearray(macbinary())
            data[1:2 + len(name) - 4] = bytes([len(name) - 4]) + name[:-4].encode()
            (self.tmp / name).write_bytes(data)
        agent = self.tmp / "SheepStationAgent.bin"
        agent.write_bytes(agent.read_bytes().replace(bytes(64), marker.encode().ljust(64, b"\0"), 1))
        bundle, disc = self.tmp / "bundle", self.tmp / "dev.img"
        for args in (["--release-bundle", "--artifact-dir", str(self.tmp), "--bundle-dir", str(bundle)],
                     ["--out", str(disc), "--without-ca", "--artifact-dir", str(self.tmp)],
                     ["--out", str(disc), "--without-ca", "--without-launcher",
                      "--artifact", f"sheepstation-agent={agent}"]):
            with self.assertRaisesRegex(SystemExit, "sheepstation-agent is a test build"):
                gt.main(args)
        with mock.patch.object(gt, "DEFAULT_LAUNCHER_DIR", self.tmp), \
                self.assertRaisesRegex(SystemExit, "sheepstation-agent is a test build"):
            gt.main(["--print-fork-pins"])
        self.assertFalse(bundle.exists() or disc.exists())

    def test_release_refuses_a_cached_launcher_dir_that_does_not_match_the_lock(self):
        """Forks pass throughout: only the guest apps lock can tell these directories apart."""
        for key in gt.known_artifacts(MANIFEST):
            (self.tmp / gt.ARTIFACT_FILENAMES[key]).write_bytes(macbinary())
        pins = {k: gt.fork_hashes(b"", bytes(256)) for k in gt.ARTIFACT_FILENAMES}
        lock, bundle = self.tmp / "lock.json", self.tmp / "bundle"

        def refused(needle):
            with mock.patch.object(gt, "release_forks", return_value=pins), \
                    self.assertRaisesRegex(SystemExit, needle):
                gt.main(["--release-bundle", "--artifact-dir", str(self.tmp),
                         "--bundle-dir", str(bundle)])
            self.assertFalse(bundle.exists())
            # The development disc (make guest-tools-disc) refuses the same directories.
            disc = self.tmp / "dev.img"
            with self.assertRaisesRegex(SystemExit, needle):
                gt.main(["--out", str(disc), "--without-ca", "--artifact-dir", str(self.tmp)])
            self.assertFalse(disc.exists())

        manifest = guest_apps_fixture.pin_launcher_dir(self, self.tmp, lock)
        report = self.tmp / "GuestSystemReport.bin"
        good = report.read_bytes()
        report.write_bytes(macbinary())  # same forks, but not the pinned file
        refused("guest-system-report is not the program pinned by lock.json")
        report.write_bytes(good)
        guest_apps_fixture.write_lock(lock, {**manifest, "content_sha256": "5" * 64})
        refused("the lock wants 5555")
        guest_apps_fixture.write_lock(lock, manifest)
        # A developer may still try one changed program on a development disc.
        changed = self.tmp / "changed.bin"
        changed.write_bytes(macbinary())
        with mock.patch.object(gt, "build", return_value=(None, None)) as build:
            gt.main(["--out", str(self.tmp / "dev.img"), "--without-ca", "--artifact-dir",
                     str(self.tmp), "--artifact", f"guest-system-report={changed}"])
        self.assertEqual(build.call_args.args[3]["guest-system-report"], changed.read_bytes())
        shutil.rmtree(self.tmp / "guest-apps")  # a directory cached before the move
        refused("no such directory")

    def test_template_needs_a_bundle_dir_and_every_artifact(self):
        with self.assertRaises(SystemExit) as cm:
            gt.main(["--template", "--out", str(self.tmp / "x.img")])
        self.assertIn("--bundle-dir", str(cm.exception))
        with self.assertRaises(SystemExit) as cm:
            gt.main(["--template", "--bundle-dir", str(self.tmp / "b")])
        self.assertIn("install-certificate", str(cm.exception))

    def test_unknown_artifact_is_refused(self):
        with self.assertRaises(SystemExit) as cm:
            gt.main(["--out", str(self.tmp / "x.img"), "--without-ca", "--without-launcher",
                     "--artifact", f"nope={self.tmp}"])
        self.assertIn("no such artifact", str(cm.exception))

    @unittest.skipUnless(shutil.which("hformat") and shutil.which("hmkdir"), "hfsutils not installed")
    def test_built_image_is_an_apm_hfs_software_disc(self):
        ca = self.tmp / "ca.der"
        ca.write_bytes(FAKE_CA)
        out = self.tmp / "gt.img"
        home = os.environ.get("HOME")
        launcher = self.tmp / "launcher.bin"
        launcher.write_bytes(macbinary())
        gt.main(["--out", str(out), "--launcher", str(launcher)])
        self.assertEqual(os.environ.get("HOME"), home)  # hfsutils ran with a private HOME
        info = media.inspect(str(out))
        self.assertEqual(info.kind, "apm-hfs-data")  # what --optical and the insert RPC take
        self.assertEqual(info.volume, MANIFEST["volume_name"])
        self.assertEqual(info.size, 16 * 1024 * 1024)
        self.assertEqual(info.size % 2048, 0)
        self.assertFalse(out.with_name(out.name + ".part").exists())
        raw_disc = out.read_bytes()
        base = gt.apm_hfs_base(raw_disc)
        self.assertEqual(raw_disc[base + 106:base + 122], bytes(16))
        self.assertEqual(int.from_bytes(raw_disc[base + 1024 + 0x64:base + 1024 + 0x68], "big"), 2)
        files = self._files(raw_disc)
        self.assertNotIn(("Start Setup",), files)
        folder = CERT["folder"]
        self.assertIn(b"10.0.2.2:4430/sheepssl-ca.crt", files[(folder, "Install in Netscape")])
        self.assertIn((folder, "Install Certificate"), files)
        self.assertIn(("Read Me",), files)
        self.assertIn(("Guest Tools Index",), files)
        self.assertIn(b"ITEM|10|1|interactive|secure-web-certificate|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|50|0|run|guest-system-report|", files[("Guest Tools Index",)])

    @unittest.skipUnless(shutil.which("hformat") and shutil.which("hmkdir"), "hfsutils not installed")
    def test_built_image_with_artifact_dir_includes_guest_system_report(self):
        art_dir = self.tmp / "launchers"
        art_dir.mkdir()
        for artifact_id in sorted(gt.known_artifacts(MANIFEST)):
            ftype = b"INIT" if artifact_id.endswith("-extension") else b"APPL"
            creator = b"NSGA" if artifact_id == "sheepstation-agent" else b"NSGT"
            (art_dir / gt.ARTIFACT_FILENAMES[artifact_id]).write_bytes(
                macbinary(ftype=ftype, creator=creator)
            )
        guest_apps_fixture.pin_launcher_dir(self, art_dir, self.tmp / "lock.json")
        out = self.tmp / "gt-all.img"
        gt.main(["--out", str(out), "--artifact-dir", str(art_dir)])
        files = self._files(out.read_bytes())
        self.assertIn(("SheepStation Setup",), files)
        self.assertIn(("Guest Tools Index",), files)
        self.assertIn(("Guest System Report", "Guest System Report"), files)
        self.assertIn(("Guest System Report", "Read Me"), files)
        self.assertNotIn(b"\n", files[("Guest System Report", "Read Me")])

    @unittest.skipUnless(shutil.which("hformat") and shutil.which("hmkdir"), "hfsutils not installed")
    def test_shipped_manifest_release_bundle_assembles_all_components(self):
        art_dir = self.tmp / "launchers"
        art_dir.mkdir()
        for artifact_id in sorted(gt.known_artifacts(MANIFEST)):
            ftype = b"INIT" if artifact_id.endswith("-extension") else b"APPL"
            creator = b"NSGA" if artifact_id == "sheepstation-agent" else b"NSGT"
            (art_dir / gt.ARTIFACT_FILENAMES[artifact_id]).write_bytes(
                macbinary(ftype=ftype, creator=creator)
            )
        guest_apps_fixture.pin_launcher_dir(self, art_dir, self.tmp / "lock.json")
        bundle = self.tmp / "bundle"
        pins = {k: gt.fork_hashes(b"", bytes(256)) for k in gt.ARTIFACT_FILENAMES}
        with mock.patch.object(gt, "DEFAULT_LAUNCHER_DIR", art_dir), \
                mock.patch.object(gt, "release_forks", return_value=pins):
            gt.main(["--release-bundle", "--bundle-dir", str(bundle)])
        self.assertEqual((bundle / gt.APPS_NOTICE).read_bytes(), guest_apps_fixture.NOTICE)
        record = json.loads((bundle / gt.BUNDLE_RECORD).read_text())
        self.assertEqual(
            sorted(record["artifacts"]),
            [
                "desktop-setup",
                "get-classic-software",
                "guest-system-report",
                "hibernate-extension",
                "install-certificate",
                "install-hosted-opengl",
                "network-check",
                "open-start-page",
                "pointer-extension",
                "restore-apple-opengl",
                "set-time-zone",
                "setup-agent",
                "setup-guest-tools",
                "setup-hibernate",
                "setup-pointer",
                "setup-printer",
                "setup-webcam",
                "shared-folder-helper",
                "sheepstation-agent",
                "sheepstation-dock",
                "sheepstation-settings",
                "system-preset",
                "webcam-extension",
            ],
        )
        key = "guest-system-report"
        raw = (art_dir / gt.ARTIFACT_FILENAMES[key]).read_bytes()
        # Staging never rewrites the caller's launcher directory.
        self.assertEqual(raw, (art_dir / "guest-apps" / gt.ARTIFACT_FILENAMES[key]).read_bytes())
        self.assertEqual(record["artifacts"][key], gt.sha256_hex(gt.release_macbinary(key, raw)))
        index = self._files((bundle / gt.TEMPLATE_NAME).read_bytes())[("Guest Tools Index",)]
        self.assertIn(b"TOOLS_DIGEST=" + record["tools_digest"].encode() + b"\r", index)
        self.assertIn("tools_digest", record)
        self.assertEqual(
            record["tools_digest"],
            gt.compute_tools_digest(MANIFEST, record["artifacts"]),
        )
        self.assertEqual(record["components"], {
            "secure-web-certificate": 2,
            "classic-web-starter": 4,
            "set-time-zone": 2,
            "sheepstation-printer": 1,
            "hibernate": 2,
            "hosted-opengl": 1,
            "network-check": 2,
            "shared-folder-helper": 3,
            "desktop-setup": 2,
            "guest-system-report": 4,
            "system-preset": 3,
            "get-classic-software": 3,
            "sheepstation-settings": 1,
            "sheepstation-dock": 2,
            "guest-agent": 6,
            "pointer": 1,
            "webcam": 2,
        })
        self.assertLessEqual(len(CERT["description"]), gt.WIZARD_SUMMARY_MAX)
        self.assertLessEqual(len(SYS_PRESET["description"]), gt.WIZARD_SUMMARY_MAX)
        files = self._files((bundle / gt.TEMPLATE_NAME).read_bytes())
        self.assertIn(("Classic Web Starter", "Open Start Page"), files)
        self.assertIn(("Classic Web Starter", "Start Page.html"), files)
        self.assertIn(b"\r\n", files[("Classic Web Starter", "Start Page.html")])
        self.assertIn(("Classic Web Starter", "Bookmarks.html"), files)
        self.assertIn(b"\r\n", files[("Classic Web Starter", "Bookmarks.html")])
        self.assertNotIn(b"\n", files[("Classic Web Starter", "Read Me")])
        self.assertIn(("Set Time Zone", "Set Time Zone"), files)
        self.assertNotIn(("Set Time Zone", "Host Time Zone"), files)
        self.assertNotIn(b"\n", files[("Set Time Zone", "Read Me")])
        self.assertIn(("Network Check", "Network Check"), files)
        self.assertIn(("Shared Folder Helper", "Shared Folder Helper"), files)
        self.assertIn(("Desktop Setup", "Desktop Setup"), files)
        self.assertIn(("Desktop Setup", "Read Me"), files)
        self.assertNotIn(b"\n", files[("Desktop Setup", "Read Me")])
        self.assertTrue(files[("Desktop Setup", "SheepStation Daylight.jpg")].startswith(b"\xff\xd8\xff"))
        self.assertTrue(files[("Desktop Setup", "SheepStation Arrival.jpg")].startswith(b"\xff\xd8\xff"))
        self.assertTrue(files[("Desktop Setup", "SheepStation Pale Moon.jpg")].startswith(b"\xff\xd8\xff"))
        self.assertTrue(files[("Desktop Setup", "SheepStation Silicon.jpg")].startswith(b"\xff\xd8\xff"))
        disc = (bundle / gt.TEMPLATE_NAME).read_bytes()
        self.assertEqual(len(disc), 16 * 1024 * 1024)
        base = gt.apm_hfs_base(disc)
        self.assertEqual(disc[base+106:base+122], bytes(16))
        self.assertEqual(int.from_bytes(disc[base + 1024 + 0x64:base + 1024 + 0x68], "big"), 2)
        self.assertNotIn(("Start Setup",), files)
        self.assertFalse(self._fd_flags(disc, ("SheepStation Setup",)) & 0x4000)
        self.assertIn(("SheepStation Setup",), files)
        self.assertIn(("Guest Tools Index",), files)
        self.assertIn(("Guest System Report", "Guest System Report"), files)
        self.assertIn(("System Preset", "System Preset"), files)
        self.assertIn(("System Preset", "Read Me"), files)
        self.assertNotIn(b"\n", files[("System Preset", "Read Me")])
        self.assertIn(b"ITEM|20|1|run|set-time-zone|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|25|1|run|sheepstation-printer|", files[("Guest Tools Index",)])
        self.assertIn(("SheepStation Printer", "Setup Printer"), files)
        self.assertIn(("SheepStation Printer", "SheepStation PDF"), files)
        self.assertIn(b"*ColorDevice: True", files[("SheepStation Printer", "SheepStation PDF")])
        self.assertIn(("SheepStation Printer", "SheepStation Architectural"), files)
        arch_ppd = files[("SheepStation Printer", "SheepStation Architectural")]
        self.assertIn(b"*PageSize ArchD/", arch_ppd)
        self.assertIn(b"*PageSize ArchE/", arch_ppd)
        self.assertIn(("SheepStation Printer", "Read Me"), files)
        self.assertNotIn(b"\n", files[("SheepStation Printer", "Read Me")])
        self.assertIn(b"ITEM|28|1|run|hibernate|", files[("Guest Tools Index",)])
        self.assertIn(("Hibernate", "Setup Hibernate"), files)
        self.assertIn(("Hibernate", "SheepStation Hibernate"), files)
        self.assertIn(("Hibernate", "Read Me"), files)
        self.assertNotIn(b"\n", files[("Hibernate", "Read Me")])
        self.assertIn(b"ITEM|30|1|interactive|network-check|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|40|1|run|shared-folder-helper|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|45|0|interactive|desktop-setup|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|50|0|run|guest-system-report|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|55|0|run|system-preset|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|60|0|run|get-classic-software|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|70|0|interactive|sheepstation-dock|", files[("Guest Tools Index",)])
        self.assertIn(b"ITEM|75|0|run|hosted-opengl|", files[("Guest Tools Index",)])
        self.assertIn(("Hosted OpenGL", "Install Hosted OpenGL"), files)
        self.assertIn(("Hosted OpenGL", "Restore Apple OpenGL"), files)
        self.assertIn(b"TOOLS_DIGEST=" + record["tools_digest"].encode("ascii") + b"\r",
                      files[("Guest Tools Index",)])
        self.assertIn(("SheepStation Dock", "SheepStation Dock"), files)
        self.assertIn(("SheepStation Dock", "Read Me"), files)
        self.assertNotIn(b"\n", files[("SheepStation Dock", "Read Me")])
        self.assertIn(("Get Classic Software", "Get Classic Software"), files)
        self.assertIn(b"Devices -> Optical Drive -> Software Library...",
                      files[("Get Classic Software", "Read Me")])
        self.assertIn(b"classic-software prepare", files[("Get Classic Software", "Read Me")])
        self.assertNotIn(b"classic-web-starter", files[("Guest Tools Index",)])
        cert_line = next(line for line in files[("Guest Tools Index",)].split(b"\r")
                         if b"|secure-web-certificate|" in line)
        self.assertFalse(cert_line.endswith(b"..."))
        preset_line = next(line for line in files[("Guest Tools Index",)].split(b"\r")
                           if b"|system-preset|" in line)
        self.assertFalse(preset_line.endswith(b"..."))
        self.assertEqual(self._fd_flags((bundle / gt.TEMPLATE_NAME).read_bytes(), ("Guest Tools Index",)) & 0x4000,
                         0x4000)

    def test_apply_macbinary_icon_flags_detects_custom_icon_and_bundle(self):
        # Plain fake MacBinary without a valid resource map is returned unchanged.
        plain = macbinary()
        self.assertEqual(gt.apply_macbinary_icon_flags(plain), plain)

        # Synthetic Classic resource fork containing BNDL + ICN# (-16455).
        # Header: data_off=256, map_off=256, data_len=0, map_len=74
        # Map: 16B hdr copy + 8B reserved + type_list_off=28 + name_list_off=74
        # Type list (starts at map+28, length 46):
        #   num_types_minus_1 = 1 (2 types) -> 2B
        #   type 0: b"BNDL", count_minus_1=0, ref_off=18 -> 8B
        #   type 1: b"ICN#", count_minus_1=0, ref_off=30 -> 8B
        #   BNDL ref (at tlist+18): id=128 (12B)
        #   ICN# ref (at tlist+30): id=-16455 (12B)
        type_list = (
            (1).to_bytes(2, "big")
            + b"BNDL" + (0).to_bytes(2, "big") + (18).to_bytes(2, "big")
            + b"ICN#" + (0).to_bytes(2, "big") + (30).to_bytes(2, "big")
            + (128).to_bytes(2, "big", signed=True) + bytes(10)
            + (-16455).to_bytes(2, "big", signed=True) + bytes(10)
        )
        map_bytes = bytes(24) + (28).to_bytes(2, "big") + (74).to_bytes(2, "big") + type_list
        rsrc = (
            (256).to_bytes(4, "big")
            + (256).to_bytes(4, "big")
            + (0).to_bytes(4, "big")
            + len(map_bytes).to_bytes(4, "big")
            + bytes(256 - 16)
            + map_bytes
        )
        updated = gt.apply_macbinary_icon_flags(macbinary(rsrc=rsrc))
        self.assertEqual(updated[73], 0x24)  # kHasBundle (0x20) | kHasCustomIcon (0x04)
        self.assertEqual(updated[122:124], bytes([129, 129]))
        self.assertEqual(updated[124:126], gt._macbinary_crc16(updated[:124]).to_bytes(2, "big"))

        if shutil.which("hformat") and shutil.which("hmkdir"):
            ca = self.tmp / "ca.der"
            ca.write_bytes(FAKE_CA)
            app = self.tmp / "SetupGuestTools.bin"
            app.write_bytes(macbinary(rsrc=rsrc))
            out = self.tmp / "icons.img"
            gt.main(["--out", str(out), "--without-launcher",
                     "--artifact", f"setup-guest-tools={app}"])
            self.assertEqual(self._fd_flags(out.read_bytes(), ("SheepStation Setup",)) & 0x2400, 0x2400)

    @unittest.skipUnless(shutil.which("hformat") and shutil.which("hmkdir"), "hfsutils not installed")
    def test_unified_os93_release_bundle_contract(self):
        art_dir = self.tmp / "launchers"
        art_dir.mkdir()
        for artifact_id in sorted(gt.known_artifacts(MANIFEST)):
            ftype = b"INIT" if artifact_id.endswith("-extension") else b"APPL"
            creator = b"NSGA" if artifact_id == "sheepstation-agent" else b"NSGT"
            (art_dir / gt.ARTIFACT_FILENAMES[artifact_id]).write_bytes(
                macbinary(ftype=ftype, creator=creator)
            )
        lock_path = self.tmp / "lock.json"
        guest_apps_fixture.pin_launcher_dir(self, art_dir, lock_path)

        ssp = gt._startup_screen_pict_mod()
        inst_rsrc = gt._build_resource_fork_multi([(b"SS93", 128, 0, b"SHEEPSTATION-OS-RECEIPT/1")])
        inst_path = self.tmp / "InstallOS93.bin"
        inst_path.write_bytes(ssp.build_macbinary_ii(
            "InstallOS93", b"Joy!peffpwpc" + bytes(64), inst_rsrc,
            file_type=b"APPL", creator=b"SS93", fd_flags=0x0400,
        ))
        sbi_df = b"Joy!peffpwpc" + b"batch-img"
        sbi_rf = gt._build_resource_fork_multi([(b"DATA", 128, 0, b"rsrc")])
        sbi_path = self.tmp / "SheepBatchImage.bin"
        sbi_path.write_bytes(ssp.build_macbinary_ii(
            "SheepBatchImage", sbi_df, sbi_rf,
            file_type=b"APPL", creator=b"SbI1", fd_flags=0,
        ))
        repo_lock = json.loads((gt.HERE / "guest-tools" / "sheepstation-apps-disc.lock.json").read_text())
        repo_lock["disc_apps"]["sheepbatchimage"]["pef_sha256"] = gt.sha256_hex(sbi_df)
        repo_lock["disc_apps"]["sheepbatchimage"]["resource_sha256"] = gt.sha256_hex(sbi_rf)
        test_lock = json.loads(lock_path.read_text())
        test_lock["disc_apps"] = repo_lock["disc_apps"]
        lock_path.write_text(json.dumps(test_lock))

        bundle = self.tmp / "unified-bundle"
        pins = {k: gt.fork_hashes(b"", bytes(256)) for k in gt.ARTIFACT_FILENAMES}
        with mock.patch.object(gt, "DEFAULT_LAUNCHER_DIR", art_dir), \
                mock.patch.object(gt, "release_forks", return_value=pins):
            gt.main([
                "--release-bundle",
                "--bundle-dir", str(bundle),
                "--with-os93",
                "--guest-installer", str(inst_path),
                "--sheepbatchimage-bin", str(sbi_path),
            ])

        disc = (bundle / gt.TEMPLATE_NAME).read_bytes()
        self.assertEqual(len(disc), 16 * 1024 * 1024)
        self.assertEqual(len(disc) % 2048, 0)
        base = gt.apm_hfs_base(disc)
        self.assertEqual(disc[base + 106:base + 122], bytes(16))
        self.assertEqual(int.from_bytes(disc[base + 1024 + 0x64:base + 1024 + 0x68], "big"), 2)
        files = self._files(disc)
        self.assertNotIn(("Start Setup",), files)
        self.assertIn(("SheepStation Setup",), files)
        self.assertIn(("OS Upgrades", "Install SheepStation OS"), files)
        self.assertIn(("OS Upgrades", "StartupScreen"), files)
        self.assertIn(("OS Upgrades", "Read Me (OS 9.3)"), files)
        self.assertIn(("OS Upgrades", "About SheepStation OS 9.3"), files)
        self.assertIn(("OS Upgrades", "Desktop Pictures", "SheepStation 9.3"), files)
        self.assertIn(("OS Upgrades", "Desktop Pictures", "SheepStation 9.3 Classic"), files)
        self.assertIn(("Applications", "SheepBatchImage"), files)
        self.assertIn(("Icon\r",), files)
        self.assertTrue((bundle / gt.UPGRADE_CATALOG_FILENAME).is_file())
        self.assertTrue((bundle / gt.UPGRADE_PIN_FILENAME).is_file())
        self.assertTrue((bundle / gt.UNIFIED_NOTICE).is_file())

    def test_resolve_guest_installer_rejects_legacy_ss93_v1_protocol(self):
        ssp = gt._startup_screen_pict_mod()
        legacy_rsrc = gt._build_resource_fork_multi([(b"SS93", 128, 0, b"SS93-v1")])
        legacy_path = self.tmp / "LegacyInstallOS93.bin"
        legacy_path.write_bytes(ssp.build_macbinary_ii(
            "InstallOS93", b"Joy!peffpwpc" + bytes(64), legacy_rsrc,
            file_type=b"APPL", creator=b"SS93", fd_flags=0x0400,
        ))
        with self.assertRaises(SystemExit) as cm:
            gt._resolve_guest_installer(explicit=legacy_path)
        self.assertIn("SS93 #128", str(cm.exception))

        valid_rsrc = gt._build_resource_fork_multi([(b"SS93", 128, 0, b"SHEEPSTATION-OS-RECEIPT/1")])
        valid_path = self.tmp / "ValidInstallOS93.bin"
        valid_path.write_bytes(ssp.build_macbinary_ii(
            "InstallOS93", b"Joy!peffpwpc" + bytes(64), valid_rsrc,
            file_type=b"APPL", creator=b"SS93", fd_flags=0x0400,
        ))
        df, _rf = gt._resolve_guest_installer(explicit=valid_path)
        self.assertTrue(df.startswith(b"Joy!peffpwpc"))

    def test_artifact_dir_resolution_and_fail_closed(self):
        art_dir = self.tmp / "launchers"
        art_dir.mkdir()
        (art_dir / "InstallCertificate.bin").write_bytes(macbinary())
        m_path = self.tmp / "manifest.json"
        m = {
            "schema": gt.SCHEMA,
            "disc_version": 2,
            "volume_name": "Test Guest Tools",
            "wizard": {"name": "Setup Guest Tools", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"},
            "components": [
                {
                    "id": "cert", "name": "Cert", "version": 1, "description": "Cert.",
                    "folder": "Cert",
                    "wizard_order": 10, "wizard_default": True, "wizard_entry": "Install", "wizard_mode": "interactive",
                    "files": [{"name": "Install", "artifact": "install-certificate", "type": "APPL", "creator": "NSGT"}],
                }
            ],
        }
        m_path.write_text(json.dumps(m))
        # Missing SetupGuestTools.bin fails closed even without hfsutils.
        with self.assertRaises(SystemExit) as cm:
            gt.main(["--manifest", str(m_path), "--release-bundle",
                     "--bundle-dir", str(self.tmp / "b"), "--artifact-dir", str(art_dir)])
        self.assertIn("setup-guest-tools", str(cm.exception))

    @unittest.skipUnless(shutil.which("hformat") and shutil.which("hmkdir"), "hfsutils not installed")
    def test_release_bundle_with_wizard_and_host_timezone(self):
        (self.tmp / "note.txt").write_text("hi\n")
        art_dir = self.tmp / "launchers"
        art_dir.mkdir()
        (art_dir / "InstallCertificate.bin").write_bytes(macbinary())
        (art_dir / "SetupGuestTools.bin").write_bytes(macbinary())
        m = {
            "schema": gt.SCHEMA,
            "disc_version": 2,
            "volume_name": "Test Guest Tools",
            "wizard": {"name": "Setup Guest Tools", "artifact": "setup-guest-tools", "type": "APPL", "creator": "NSGT"},
            "components": [
                {
                    "id": "tz", "name": "Time Zone", "version": 1, "description": "TZ.",
                    "folder": "Set Time Zone",
                    "wizard_order": 5, "wizard_default": True, "wizard_entry": "Install", "wizard_mode": "interactive",
                    "files": [
                        {"name": "Install", "artifact": "install-certificate", "type": "APPL", "creator": "NSGT"},
                        {"name": "Time Zone", "host": "host-timezone", "reserve_bytes": 256, "type": "TEXT", "creator": "ttxt"},
                    ],
                }
            ],
        }
        m_path = self.tmp / "manifest.json"
        m_path.write_text(json.dumps(m))
        bundle = self.tmp / "bundle"
        with mock.patch.object(gt, "DEFAULT_LAUNCHER_DIR", art_dir):
            gt.main(["--manifest", str(m_path), "--release-bundle", "--bundle-dir", str(bundle)])
        record = json.loads((bundle / gt.BUNDLE_RECORD).read_text())
        self.assertEqual(sorted(record["artifacts"]), ["install-certificate", "setup-guest-tools"])
        files = self._files((bundle / gt.TEMPLATE_NAME).read_bytes())
        self.assertIn(("Setup Guest Tools",), files)
        self.assertIn(("Guest Tools Index",), files)
        self.assertEqual(files[("Set Time Zone", "Time Zone")], bytes(256))

    @unittest.skipUnless(shutil.which("hformat") and shutil.which("hmkdir"), "hfsutils not installed")
    def test_two_component_template_bundle(self):
        path, m = two_components(self.tmp)
        prog = self.tmp / "p.bin"
        prog.write_bytes(macbinary())
        bundle = self.tmp / "bundle"
        gt.main(["--manifest", str(path), "--template", "--bundle-dir", str(bundle),
                 "--artifact", f"install-certificate={prog}"])
        record = json.loads((bundle / gt.BUNDLE_RECORD).read_text())
        disc = (bundle / gt.TEMPLATE_NAME).read_bytes()
        self.assertEqual(record["schema"], gt.BUNDLE_SCHEMA)
        self.assertEqual(record["disc_version"], 3)
        self.assertEqual(record["components"], {"alpha": 2, "beta": 1})
        self.assertEqual(record["template_sha256"], hashlib.sha256(disc).hexdigest())
        self.assertEqual((bundle / "guest-tools.json").read_bytes(), path.read_bytes())
        self.assertEqual((bundle / gt.BUNDLE_NOTICE).read_bytes(), gt.LAUNCHER_NOTICE.read_bytes())
        files = self._files(disc)
        self.assertEqual(files[("Beta Tool", "Cert")], bytes(4096))  # placeholder, one extent
        self.assertEqual(files[("Alpha Tool", "Read Me")], b"Alpha\rline two\r")
        self.assertIn(b"Alpha Tool (version 2)", files[("Read Me",)])
        self.assertIn(b"Beta Tool (version 1)", files[("Read Me",)])

    @staticmethod
    def _files(disc):
        import io
        from sheeplib import hfs
        vol = hfs.HfsVolume(io.BytesIO(disc), base=gt.apm_hfs_base(disc))
        records, _folders = vol.catalog_records()
        return {vol.path_of(r): vol.read_fork(r) for r in records}

    @staticmethod
    def _fd_flags(disc, path):
        import io
        from sheeplib import hfs
        vol = hfs.HfsVolume(io.BytesIO(disc), base=gt.apm_hfs_base(disc))
        records, _folders = vol.catalog_records()
        return next(r.fd_flags for r in records if vol.path_of(r) == path)


if __name__ == "__main__":
    unittest.main()
