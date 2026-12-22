"""Prepare and stage Classic Software packages on a macOS host."""

from __future__ import annotations

import argparse
import ctypes
import errno
import json
import os
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

_CORE_DIR = str(Path(__file__).resolve().parents[1] / "core")
if _CORE_DIR not in sys.path:
    sys.path.insert(0, _CORE_DIR)
import apm

from . import catalog, hfs, media, software_stage

INDEX_NAME = "Classic Software Index"
INDEX_HEADER = "SHEEPSTATION-CLASSIC-SOFTWARE/1"
LAUNCHER_NAME = "Get Classic Software"
PAYLOAD_DIR_NAME = "Classic Software Payload"
READ_ME_NAME = "Read Me"
DEFAULT_VOLUME_NAME = "Classic Software"
DEFAULT_STAGE_CACHE = Path.home() / "Library" / "Application Support" / "SheepStation" / "staged"
TEXT_FINDER_INFO = b"TEXTttxt" + bytes(24)
# Fixed mtime (2001-01-01 UTC) for generated disc files so repeated staging of
# identical selections hits software_stage.stage()'s content-addressed cache.
_DETERMINISTIC_MTIME = 978307200
RENAME_EXCL = 0x00000004  # Darwin <sys/stdio.h>
_APM_HEADER_BYTES = 257 * apm.BS  # DDR + up to media.MAX_MAP_ENTRIES (256) PM blocks


@dataclass(frozen=True)
class Package:
    id: str
    title: str
    kind: str
    credit: str
    description: str
    source: str
    license: str
    url: str
    selectable: bool = True
    default_selected: bool = False
    size_bytes: int | None = None
    sha256: str | None = None
    folder: str | None = None
    app: str | None = None
    finder_identity: bytes | None = None
    support: tuple[str, ...] | None = None
    subpath: str | None = None
    publish_name: str | None = None


# Publisher and Internet Archive packages carry pinned SHA-256 checksums and
# curated archive layouts. Macintosh Garden entries are link-out only and are
# never downloaded automatically.
PACKAGES: tuple[Package, ...] = (
    Package(
        id="graphicconverter",
        title="GraphicConverter 5.9.5",
        kind="app",
        credit="Lemke Software",
        description="Browse, edit, and convert images in Classic Mac OS.",
        source="publisher",
        license="Freeware (Classic)",
        url="https://www.lemkesoft.org/files/old_gc/gc595usclassic.sit",
        selectable=True,
        default_selected=True,
        size_bytes=10810030,
        sha256="56005c56bfb01fd24ef0e67a9364f983c7380c89c567d81e8e9c10cebb1ff6a5",
        folder="GraphicConverter US Classic",
        app="GraphicConverter Classic",
        finder_identity=b"APPLGKON",
        # TWAIN Support contains an installer and system components. Keep the
        # standalone editor, image effects, documentation, and folder icon.
        support=("Edges", "GC_Users_Guide.pdf", "Hagens GC Manual (Demo).pdf",
                 "History.txt", "Icon\r", "Shortcuts E.pdf", "Troubleshooting.pdf"),
    ),
    Package(
        id="audion",
        title="Audion 3.0.2",
        kind="app",
        credit="Panic",
        description="Play audio CDs, MP3s, and other audio files.",
        source="publisher",
        license="Freeware",
        url="https://download.panic.com/audion/Audion%203.0.2%209.sit.bin",
        selectable=True,
        default_selected=True,
        size_bytes=2283648,
        sha256="8e17da25a8e43372b074659392d12a050f61e9a3407e5aaa8d6e6a682e037264",
        folder="Audion 3.0.2a 9",
        app="Audion 3",
        finder_identity=b"APPLAudn",
        # Goodies contains optional executables outside the player itself.
        support=("About Audion", "Audion Help", "Faces", "Playlists", "Plug-Ins", "help"),
    ),
    Package(
        id="maczip",
        title="MacZip 1.06",
        kind="app",
        credit="Dirk Haase / Info-ZIP (via Internet Archive)",
        description="Create and extract ZIP archives in Classic Mac OS.",
        source="internet-archive",
        license="Freeware (Info-ZIP)",
        url="https://archive.org/download/tucows_206993_MacZip/maczip.sit",
        selectable=True,
        default_selected=True,
        size_bytes=282906,
        sha256="06c74b712c90788859219217d6e5b693222c6bf55bf4bc965021020d4b7020f7",
        folder="MacZip 1.06 final",
        app="MacZip (FAT)",
        finder_identity=b"APPLIZip",
        support=("HISTORY.TXT", "LICENSE", "README.TXT", "ReadMe.1st",
                 "do_cmd Example", "maczip.env"),
    ),
    Package(
        id="soundapp",
        title="SoundApp 2.7.3",
        kind="app",
        credit="Norman Franke (via Internet Archive)",
        description="Play and convert classic Mac audio formats (AIFF, WAV, MOD, MP3).",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_206360_SoundApp/soundappppc.sit",
        selectable=True,
        default_selected=True,
        size_bytes=607872,
        sha256="e83f3fa16683b22a4bd06645d8111d792feb114d20e2b5038070f8ea2d9f8b16",
        folder="SoundAppPPC Folder",
        app="SoundApp PPC",
        finder_identity=b"APPLSCPL",
        support=("SoundApp Read Me",),
    ),
    Package(
        id="icab",
        title="iCab 3.0.5",
        kind="app",
        credit="Alexander Clauss",
        description="Native PowerPC web browser with HTML 4 and CSS support.",
        source="publisher",
        license="Shareware",
        url="https://icab.clauss-net.de/icab/iCab305_PPC_E.sit",
        selectable=True,
        default_selected=False,
        size_bytes=2406992,
        sha256="268cdb76bd134666f4d104c14348bf971204f8bd7dfed804cbb776cd4c27ca5e",
        folder="iCab305_PPC_E",
        publish_name="iCab 3.0.5",
        app="iCab",
        finder_identity=b"APPLiCAB",
        support=("Contact", "iCab 3.0.5 (E).html"),
    ),
    Package(
        id="classilla",
        title="Classilla 9.3.3",
        kind="app",
        credit="Cameron Kaiser / Floodgap (via Internet Archive)",
        description="Open-source Mozilla-based web browser built for Mac OS 9.",
        source="internet-archive",
        license="Open Source (MPL/GPL/LGPL)",
        url="https://archive.org/download/classilla-9.3.3/Classilla%209.3.3.sit",
        selectable=True,
        default_selected=False,
        size_bytes=24892003,
        sha256="ac5898c91efbec5d792d0740f4730926135926acc435f1c20c1168bf816ed1ad",
        folder="Classilla 9.3.3",
        subpath="Classilla",
        publish_name="Classilla",
        app="Classilla",
        finder_identity=b"APPLMOZZ",
        support=None,
    ),
    Package(
        id="resedit",
        title="ResEdit 2.1.3",
        kind="app",
        credit="Apple (via Internet Archive)",
        description="Classic Apple resource, icon, and Type/Creator editor.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_207025_ResEdit/resedit.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=645965,
        sha256="ed1fd4ad22d07983857a64fee00f85cf9ce31473327320a03e3c5a7670438f10",
        folder="Apple ResEdit 2.1.3",
        app="ResEdit 2.1.3",
        finder_identity=b"APPLRSED",
        support=("About ResEdit 2.1.3", "Examples"),
    ),
    Package(
        id="tattletech",
        title="TattleTech 2.84",
        kind="app",
        credit="John Mancino (via Internet Archive)",
        description="Classic Mac hardware, memory, extension, and system profiler.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_207028_TattleTech/tattletech.sit",
        selectable=True,
        default_selected=False,
        size_bytes=385308,
        sha256="22844479951d7d39e9e1817ecd9fa91a2c429621a7bc72e949dffe87ba23ccd8",
        folder="TattleTech 2.84ƒ",
        publish_name="TattleTech 2.84",
        app="TattleTech 2.84",
        finder_identity=b"APPLTt\x83k",
        # Debug Support/ contains control-character filenames; omit it from the
        # curated payload so staging and HFS copy stay clean.
        support=("TattleTech 2.84 READ ME",),
    ),
    Package(
        id="fetch",
        title="Fetch 4.0.3",
        kind="app",
        credit="Fetch Softworks (via Internet Archive)",
        description="Classic Mac FTP client for transferring files.",
        source="internet-archive",
        license="Shareware ($25)",
        url="https://archive.org/download/tucows_206633_Fetch/fetchftp.sit",
        selectable=True,
        default_selected=False,
        size_bytes=1310958,
        sha256="4ab5c3cb0138ffa04c14d160a487b4406c93f72fbd1c5ec8d2957c0b528e1c59",
        folder="Fetch 4.0.3 Folder",
        publish_name="Fetch 4.0.3",
        app="Fetch 4.0.3",
        finder_identity=b"APPLFTCh",
        support=("Fetch 4.0.3 ReadMe", "Fetch Example Scripts"),
    ),
    Package(
        id="tex-edit",
        title="Tex-Edit 2.7.2",
        kind="app",
        credit="Tom Bender",
        description="Lightweight classic styled-text editor for Mac OS 9.",
        source="publisher",
        license="Freeware",
        url="https://www.tex-edit.com/software/tex-edit2.7.2.sit.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=263703,
        sha256="7c6d6e433b0abb38a5a527d9f2adba36ca078ff7c63259501d8b5f7d1efe20ff",
        folder="Tex-Edit 2.7.2",
        app="Tex-Edit",
        finder_identity=b"APPLTBB5",
        support=("ASCII Fonts", "Revision History", "Tex-Edit Reference",
                 "Welcome to Tex-Edit!"),
    ),
    Package(
        id="theme-glassworks-granite",
        title="GlassWorks Granite 1.0",
        kind="theme",
        credit="Riverbed Software (via Internet Archive)",
        description="Glossy graphite/granite native Appearance theme. No restart needed.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_204262_GlassWorks_Granite/gwgranite.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=727492,
        sha256="fb5218176af2fae1aa1e178ebdc8d6031b4bcd00a914e0aef622554cbef42ce0",
        folder="GlassWorks Granite",
        app="GlassWorks Granite",
        finder_identity=b"thmeRBSW",
    ),
    Package(
        id="theme-aerial",
        title="Aerial 1.1",
        kind="theme",
        credit="Aisys (via Internet Archive)",
        description="Clean, crisp native Appearance Manager theme. No restart needed.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_204260_Aerial/aerial.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=1409657,
        sha256="3369ed80e323c2c6edaa7550e967bf400d5396c5d23368765b3e355d814c6b42",
        folder="aerial1.1 Folder",
        subpath="put in Themes folder",
        app="Aerial",
        finder_identity=b"thmeaisy",
    ),
    Package(
        id="theme-tubular-sky",
        title="Tubular Sky Paper 1.0",
        kind="theme",
        credit="Laine D. Lee / Eric Lob (via Internet Archive)",
        description="Paper native theme with OS X-style traffic-light window controls.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_204276_Tubular_Sky/TubularSky.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=451165,
        sha256="c1fdcacdcba4b580aa5a50a217c6627566bbb54904c550b7125e462ff7b79f87",
        folder="Tubular_Sky_Paper",
        app="Tubular Sky Paper",
        finder_identity=b"thmejthm",
    ),
    Package(
        id="theme-blueberry-paper",
        title="Blueberry Paper 1.0",
        kind="theme",
        credit="Laine D. Lee / Eric Lob (via Internet Archive)",
        description="iMac Blueberry Paper native Appearance theme. No restart needed.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_204270_Blueberry_Paper/blueberry.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=211798,
        sha256="ffb6f8eadc1d3f535eb37dcc23fb7a3e8f49f2bcec4846db0f0b552345156860",
        folder="blueberry_paper Folder",
        app="Blueberry Paper",
        finder_identity=b"thmejthm",
    ),
    Package(
        id="theme-canditech",
        title="CandiTech 1.0",
        kind="theme",
        credit="Dennis Norrgard / MacThemes (via Internet Archive)",
        description="High-contrast purple-tech native theme with multiple variations.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_204268_CandiTech/CandiTech.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=258765,
        sha256="e35dd5a2633b72ca23625e3294e0054d40371607cf6970e5f22fd20c1f8c88c6",
        folder="CandiTech",
        app="CandiTech",
        finder_identity=b"thmeTHEM",
    ),
    Package(
        id="theme-dsg",
        title="DSG Theme 1.0",
        kind="theme",
        credit="DS Group (via Internet Archive)",
        description="Dark futuristic metallic chrome native Appearance theme.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_204259_DSGTheme/DSGTheme.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=192189,
        sha256="ed4a79c6aa67724420a2217ce0a765a180e75797202f729020a4c1ae91d2822e",
        folder="DSGTheme",
        app="DSG Theme",
        finder_identity=b"thmeDSGt",
    ),
    Package(
        id="finderpop",
        title="FinderPop 1.9.2",
        kind="control-panel",
        credit="Turlough O'Connor (via Internet Archive)",
        description="Adds contextual menu shortcuts and a click-and-hold launcher. Restart required.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_206891_FinderPop/finderpop.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=549879,
        sha256="a42ab23c46dabbcce975cabcecdf631e1bcd92e8a87a2a2a855804785e2c11b3",
        folder="FinderPop192",
        app="FinderPop",
        finder_identity=b"cdevcspX",
    ),
    Package(
        id="power-windows",
        title="Power Windows 2.4.5",
        kind="control-panel",
        credit="Gregory D. Landweber (via Internet Archive)",
        description="Drag live window contents with translucent window dragging. Restart required.",
        source="internet-archive",
        license="Shareware ($10)",
        url="https://archive.org/download/tucows_206915_Power_Windows/powerwindows.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=114538,
        sha256="5b9674bee86e4bf872444dc2ca0838710e058fc0faec1b97040d5fb4afd5bc64",
        folder="Power Windows 2.4.5",
        app="Power Windows",
        finder_identity=b"cdevpWin",
    ),
    Package(
        id="smoothtype",
        title="SmoothType 2.3.1",
        kind="control-panel",
        credit="Gregory D. Landweber (via Internet Archive)",
        description="Anti-aliased text rendering for TrueType and Type 1 fonts. Restart required.",
        source="internet-archive",
        license="Shareware ($10)",
        url="https://archive.org/download/tucows_204300_SmoothType/smoothtype.sit",
        selectable=True,
        default_selected=False,
        size_bytes=81750,
        sha256="de13b873fd22aa2229705e4a325e7fa623e1924eb7117a0123b2f14f05ba787c",
        folder="SmoothType 2.3.1",
        app="SmoothType",
        finder_identity=b"cdevgreg",
    ),
    Package(
        id="smart-scroll",
        title="Smart Scroll 3.7.3",
        kind="control-panel",
        credit="Marc Moini (via Internet Archive)",
        description="Proportional thumbs, live scrolling, double arrows, and scroll speed control for legacy and OS 9 apps. Restart required.",
        source="internet-archive",
        license="Shareware",
        url="https://archive.org/download/tucows_206900_Smart_Scroll/smartscroll.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=205423,
        sha256="a87f8907da0b97d8b905f0a9fcd8fada4ea19f3ee7f074194ceb8246793adce2",
        folder="Smart Scroll 3.7.3",
        app="Smart Scroll",
        finder_identity=b"cdevMMB2",
    ),
    Package(
        id="window-monkey",
        title="Window Monkey 1.3.1",
        kind="control-panel",
        credit="Tiger Technologies (via Internet Archive)",
        description="Adds a universal Window menu to every app and custom Finder window backgrounds. Restart required.",
        source="internet-archive",
        license="Shareware ($19.95)",
        url="https://archive.org/download/tucows_204229_Window_Monkey/windowmonkey.sit",
        selectable=True,
        default_selected=False,
        size_bytes=635865,
        sha256="2287f48a33304f7a1ffcd648d73f5e1780a5fa6f572a30877460f66b1cba9eeb",
        folder="Window Monkey 1.3.1",
        app="Window Monkey",
        finder_identity=b"cdevPoco",
    ),
    Package(
        id="behierarchic",
        title="BeHierarchic 4.2",
        kind="control-panel",
        credit="Fabien Octave (via Internet Archive)",
        description="Supercharges the Apple Menu with deep hierarchical browsing and recent items. Restart required.",
        source="internet-archive",
        license="Shareware ($10)",
        url="https://archive.org/download/tucows_207287_BeHierarchic/behierarchic.hqx",
        selectable=True,
        default_selected=False,
        size_bytes=424469,
        sha256="0c26bec996945ea51a09c4a0209d269082be36010d346a3c48e3a1279d6744b4",
        folder="BeHierarchic4.2",
        app="BeHierarchic",
        finder_identity=b"APPCBeHr",
    ),
    Package(
        id="dialog-view",
        title="Dialog View 2.3.3",
        kind="control-panel",
        credit="James W. Walker (via Internet Archive)",
        description="Resizes and customizes legacy System 7 Standard File Open/Save dialogs. Restart required.",
        source="internet-archive",
        license="Shareware ($10)",
        url="https://archive.org/download/tucows_206912_Dialog_View/dialogview.sit",
        selectable=True,
        default_selected=False,
        size_bytes=144691,
        sha256="63a38e6092f9b0abe6390bef1e0378f73e42fdf0dd90dc8184f0abcf9af30917",
        folder="Dialog View 2.3.3 ƒ",
        app="Dialog View",
        finder_identity=b"cdevDlgV",
    ),
    Package(
        id="okey-dokey-pro",
        title="Okey Dokey Pro 2.0.3",
        kind="control-panel",
        credit="Dan Walkowski (via Internet Archive)",
        description="Automatically presses the default button in modal dialogs after a short delay. Restart required.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_206895_Okey_Dokey_Pro/okeydokeypro.sit",
        selectable=True,
        default_selected=False,
        size_bytes=29873,
        sha256="c90dfd710625e6c5fe42165d5246ae8ef72b96a26a1b9198d9a741776ac78340",
        folder="Okey Dokey Pro 2 Folder",
        app="Okey Dokey Pro",
        finder_identity=b"cdevOKEY",
    ),
    Package(
        id="smaller-font-smoothing",
        title="SmallerFontSmoothing 1.0.1",
        kind="extension",
        credit="Steven Bytnar (via Internet Archive)",
        description="Freeware patch allowing Mac OS 9's native font smoothing below 12 pt. Restart required.",
        source="internet-archive",
        license="Freeware",
        url="https://archive.org/download/tucows_206979_SmallerFontSmoothing/smallerfontsmoothing.sit",
        selectable=True,
        default_selected=False,
        size_bytes=57147,
        sha256="100e123315d41804bd9d4599a0472b2908bfde1b43ee50deaa14135982bee509",
        folder="SmallerFontSmoothing",
        app="SmallerFontSmoothing",
        finder_identity=b"INITFntH",
    ),
    Package(
        id="carbonlib",
        title="CarbonLib 1.6.1",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Latest Carbon compatibility library for Mac OS 9. Download manually to update System Folder:Extensions.",
        source="macintosh-garden",
        license="Freeware (Apple)",
        url="http://macintoshgarden.org/apps/carbonlib",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="liteswitch",
        title="LiteSwitch 1.6",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Alt-Tab / Command-Tab style graphical application switcher for Mac OS 9.",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/liteswitch",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="bbedit-lite",
        title="BBEdit Lite 6.1.2",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Classic programmer and plain-text editor (ships as a self-mounting image).",
        source="macintosh-garden",
        license="Freeware",
        url="http://macintoshgarden.org/apps/bbedit-lite-612",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="snitch",
        title="Snitch 2.6.5",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Edit file Type, Creator, and Finder flags directly inside Finder's Get Info window (installer).",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/snitch",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="default-folder",
        title="Default Folder 3.1.5",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Enhances legacy and Navigation Services Open/Save dialogs with Favorites and Recent folders (installer).",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/default-folder",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="kaleidoscope",
        title="Kaleidoscope 2.3.1",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Classic full UI theme engine with thousands of community schemes (installer).",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/kaleidoscope",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="dragthing",
        title="DragThing",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Beloved classic Mac dock and launcher. DragThing 2.9 installs on stock Mac OS 9; DragThing 4.6.1 requires CarbonLib 1.6+.",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/dragthing",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="action-files",
        title="ACTION Files 1.5.4",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Replaces legacy System 7 Open/Save dialogs with resizable Platinum file browsers (installer).",
        source="macintosh-garden",
        license="Commercial",
        url="http://macintoshgarden.org/apps/action-files",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="action-menus",
        title="ACTION Menus 1.0.3",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Customizable menus, color-coded items, and hierarchical Apple menu tools (installer).",
        source="macintosh-garden",
        license="Commercial",
        url="http://macintoshgarden.org/apps/action-menus",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="scrollability",
        title="Scrollability",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Adds Photoshop-style grabber-hand scrolling to classic Mac OS 8/9 applications.",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/scrollability",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="popchar",
        title="PopChar",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Quick menu-bar corner palette for inserting special MacRoman characters and symbols.",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/popchar",
        selectable=False,
        default_selected=False,
    ),
    Package(
        id="snapz-pro-2",
        title="Snapz Pro 2",
        kind="link-out",
        credit="Hosted by Macintosh Garden",
        description="Classic Mac OS screenshot and QuickTime screen recording utility.",
        source="macintosh-garden",
        license="Shareware",
        url="http://macintoshgarden.org/apps/snapz-pro-2",
        selectable=False,
        default_selected=False,
    ),
)


def catalog_entries() -> list[dict[str, object]]:
    """Return the machine-readable Classic Software catalog list."""
    return [
        {
            "id": pkg.id,
            "title": pkg.title,
            "kind": pkg.kind,
            "credit": pkg.credit,
            "description": pkg.description,
            "default_selected": pkg.default_selected,
            "license": pkg.license,
            "size_bytes": pkg.size_bytes,
            "source": pkg.source,
            "url": pkg.url,
            "selectable": pkg.selectable,
        }
        for pkg in PACKAGES
    ]


def _progress_reporter(enabled: bool):
    """Return the versioned JSON-lines progress sink shared with `sheep stage`."""
    if not enabled:
        return None

    class _Reporter:
        def __init__(self, *, item: str | None = None,
                     item_index: int | None = None, item_total: int | None = None):
            self._item = item
            self._item_index = item_index
            self._item_total = item_total

        def __call__(self, phase: str, *, completed=None, total=None) -> None:
            payload: dict[str, object] = {
                "version": 1, "phase": phase, "completed": completed, "total": total,
            }
            if self._item is not None:
                payload["item"] = self._item
            if self._item_index is not None and self._item_total is not None:
                payload["itemIndex"] = self._item_index
                payload["itemTotal"] = self._item_total
            print("SHEEP_PROGRESS " + json.dumps(payload, separators=(",", ":")),
                  file=sys.stderr, flush=True)

        def for_item(self, item: str, item_index: int, item_total: int) -> "_Reporter":
            return _Reporter(item=item, item_index=item_index, item_total=item_total)

    return _Reporter()


def _install_progress_cancel_handler(enabled: bool) -> None:
    if enabled:
        # Turn SIGTERM into an exception so try/finally blocks unlink any unique
        # partial download or temporary staging directory before exit.
        signal.signal(signal.SIGTERM,
                      lambda _signum, _frame: (_ for _ in ()).throw(OSError("cancelled")))


def _resolve_packages(ids: Sequence[str] | None) -> list[Package]:
    if ids is None:
        selected = [pkg for pkg in PACKAGES if pkg.selectable and pkg.default_selected]
        if not selected:
            raise catalog.CatalogError("no default Classic Software packages configured")
        return selected
    if not ids:
        raise catalog.CatalogError("no Classic Software packages selected")
    by_id = {pkg.id: pkg for pkg in PACKAGES}
    selected: list[Package] = []
    seen: set[str] = set()
    for pkg_id in ids:
        pkg = by_id.get(pkg_id)
        if pkg is None:
            raise catalog.CatalogError(f"unknown Classic Software package id: {pkg_id!r}")
        if not pkg.selectable or pkg.kind == "link-out":
            raise catalog.CatalogError(
                f"{pkg.id}: link-out entry cannot be downloaded automatically ({pkg.url})")
        if pkg.id not in seen:
            seen.add(pkg.id)
            selected.append(pkg)
    return selected


def _validate_basename(name: str, label: str) -> str:
    """Enforce the exact basename contract enforced by Get Classic Software."""
    if not name or name in {".", ".."} or any(sep in name for sep in "/:\\|"):
        raise software_stage.StageError(f"{label}: invalid classic Mac basename {name!r}")
    try:
        encoded = name.encode("mac_roman")
    except UnicodeEncodeError as exc:
        raise software_stage.StageError(
            f"{label}: basename {name!r} cannot be represented in MacRoman") from exc
    if not 1 <= len(encoded) <= 31:
        raise software_stage.StageError(
            f"{label}: basename {name!r} exceeds 31 MacRoman bytes")
    if any(b < 0x20 or b == 0x7F for b in encoded):
        raise software_stage.StageError(
            f"{label}: basename {name!r} contains control characters")
    return name


def _set_finder_info(path: Path, finder_info: bytes) -> None:
    if len(finder_info) != 32:
        raise ValueError(f"FinderInfo must be 32 bytes, got {len(finder_info)}")
    result = subprocess.run(
        ["/usr/bin/xattr", "-wx", "com.apple.FinderInfo", finder_info.hex(), str(path)],
        text=True, capture_output=True, timeout=10)
    if result.returncode:
        raise software_stage.StageError(
            f"could not set FinderInfo on {path.name}: {result.stderr.strip()}")


def _write_classic_file(dest: Path, data_fork: bytes, rsrc_fork: bytes,
                        finder_info: bytes) -> None:
    dest.write_bytes(data_fork)
    if rsrc_fork:
        (dest / "..namedfork" / "rsrc").write_bytes(rsrc_fork)
    _set_finder_info(dest, finder_info)


def _resource_fork_finder_flags_hi(rsrc_fork: bytes) -> int:
    """Derive kHasCustomIcon / kHasBundle flags from a Mac resource fork.

    Retro68 emits fdFlags=0 on .bin outputs. Setting kHasCustomIcon (0x0400)
    when ICN# (-16455) exists and kHasBundle (0x2000) when BNDL exists lets
    Classic Mac Finder show the launcher's custom icon while leaving minimal
    synthetic test fixtures untouched.
    """
    if len(rsrc_fork) < 16:
        return 0
    map_off = int.from_bytes(rsrc_fork[4:8], "big")
    map_len = int.from_bytes(rsrc_fork[12:16], "big")
    if map_off < 16 or map_len < 30 or map_off + map_len > len(rsrc_fork):
        return 0
    map_end = map_off + map_len
    type_list_rel = int.from_bytes(rsrc_fork[map_off + 24:map_off + 26], "big")
    tlist = map_off + type_list_rel
    if type_list_rel < 28 or tlist + 2 > map_end:
        return 0
    num_types = (int.from_bytes(rsrc_fork[tlist:tlist + 2], "big") + 1) & 0xFFFF
    if tlist + 2 + num_types * 8 > map_end:
        return 0

    flags_hi = 0
    for i in range(num_types):
        entry = tlist + 2 + i * 8
        rtype = rsrc_fork[entry:entry + 4]
        count = int.from_bytes(rsrc_fork[entry + 4:entry + 6], "big") + 1
        ref_rel = int.from_bytes(rsrc_fork[entry + 6:entry + 8], "big")
        refs = tlist + ref_rel
        if refs + count * 12 > map_end:
            continue
        if rtype == b"BNDL" and count >= 1:
            flags_hi |= 0x20  # kHasBundle (0x2000)
        elif rtype == b"ICN#":
            for j in range(count):
                res_id = int.from_bytes(
                    rsrc_fork[refs + j * 12:refs + j * 12 + 2], "big", signed=True)
                if res_id == -16455:
                    flags_hi |= 0x04  # kHasCustomIcon (0x0400)
                    break
    return flags_hi


def _write_macbinary_app(macbinary_bytes: bytes, dest: Path) -> None:
    """Decode a MacBinary I/II application to `dest` with both forks and FinderInfo."""
    if (len(macbinary_bytes) < 128
            or macbinary_bytes[0] != 0
            or not 1 <= macbinary_bytes[1] <= 63):
        raise software_stage.StageError("launcher is not a valid MacBinary file")
    ftype = macbinary_bytes[65:69]
    creator = macbinary_bytes[69:73]
    if ftype != b"APPL":
        raise software_stage.StageError(
            f"launcher MacBinary must have type APPL, got {ftype!r}")
    dlen = int.from_bytes(macbinary_bytes[83:87], "big")
    rlen = int.from_bytes(macbinary_bytes[87:91], "big")
    sec_len = (int.from_bytes(macbinary_bytes[120:122], "big")
               if macbinary_bytes[122] >= 129 else 0)
    data_off = 128 + ((sec_len + 127) // 128) * 128
    rsrc_off = data_off + ((dlen + 127) // 128) * 128
    if data_off + dlen > len(macbinary_bytes) or rsrc_off + rlen > len(macbinary_bytes):
        raise software_stage.StageError("launcher MacBinary is truncated")
    data_fork = macbinary_bytes[data_off:data_off + dlen]
    rsrc_fork = macbinary_bytes[rsrc_off:rsrc_off + rlen]
    if not rsrc_fork:
        raise software_stage.StageError("launcher MacBinary has an empty resource fork")
    flags_hi = macbinary_bytes[73] | _resource_fork_finder_flags_hi(rsrc_fork)
    flags_lo = macbinary_bytes[101] if macbinary_bytes[122] >= 129 else 0
    finder_info = ftype + creator + bytes((flags_hi, flags_lo)) + bytes(22)
    _write_classic_file(dest, data_fork, rsrc_fork, finder_info)


def _extract_launcher_from_template(template_img: Path, dest: Path) -> None:
    """Extract `Get Classic Software` from a guest-tools APM/HFS template image."""
    template_img = Path(template_img)
    if not template_img.is_file():
        raise software_stage.StageError(f"guest-tools template not found: {template_img}")
    with template_img.open("rb") as fp:
        header = fp.read(_APM_HEADER_BYTES)
        try:
            _count, parts = apm.parse(header)
        except (ValueError, struct.error) as exc:
            raise software_stage.StageError(
                f"invalid guest-tools template {template_img}: {exc}") from exc
        hfs_parts = [p for p in parts if p.type == "Apple_HFS"]
        if len(hfs_parts) != 1:
            raise software_stage.StageError(
                f"expected 1 Apple_HFS partition in {template_img}, found {len(hfs_parts)}")
        part = hfs_parts[0]
        try:
            vol = hfs.HfsVolume(fp, base=part.start * apm.BS, size=part.count * apm.BS)
            files, _folders = vol.catalog_records()
            match = next(
                (rec for rec in files
                 if vol.path_of(rec) == (LAUNCHER_NAME, LAUNCHER_NAME)),
                None,
            )
            if match is None:
                raise software_stage.StageError(
                    f"{LAUNCHER_NAME} not found in guest-tools template {template_img}")
            data_fork = vol.read_fork(match, resource=False)
            rsrc_fork = vol.read_fork(match, resource=True)
        except hfs.HfsError as exc:
            raise software_stage.StageError(
                f"could not read guest-tools template {template_img}: {exc}") from exc
    if match.ftype != b"APPL" or len(match.creator) != 4 or not rsrc_fork:
        raise software_stage.StageError(
            f"invalid {LAUNCHER_NAME} launcher metadata in {template_img}")
    finder_info = match.ftype + match.creator + match.fd_flags.to_bytes(2, "big") + bytes(22)
    _write_classic_file(dest, data_fork, rsrc_fork, finder_info)


def _resolve_launcher(
    *,
    launcher: Path | None = None,
    guest_tools_template: Path | None = None,
) -> tuple[Path | None, Path | None]:
    if launcher is not None and guest_tools_template is not None:
        raise software_stage.StageError(
            "specify at most one of --launcher or --guest-tools-template")
    if launcher is not None:
        resolved = Path(launcher).expanduser()
        if not resolved.is_file():
            raise software_stage.StageError(f"launcher not found: {resolved}")
        return resolved, None
    if guest_tools_template is not None:
        resolved = Path(guest_tools_template).expanduser()
        if not resolved.is_file():
            raise software_stage.StageError(f"guest-tools template not found: {resolved}")
        return None, resolved

    sheepshaver_dir = Path(__file__).resolve().parents[2]
    dev_launcher = (
        sheepshaver_dir / "build" / "guest-tools" / "launcher" / "GetClassicSoftware.bin")
    if dev_launcher.is_file():
        return dev_launcher, None
    dev_template = (
        sheepshaver_dir / "build" / "guest-tools" / "bundle"
        / "sheepstation-guest-tools-template.img")
    if dev_template.is_file():
        return None, dev_template
    contents = software_stage._app_contents_dir()
    if contents is not None:
        bundled_template = (
            contents / "Resources" / "guest-tools"
            / "sheepstation-guest-tools-template.img")
        if bundled_template.is_file():
            return None, bundled_template
    raise software_stage.StageError(
        "Get Classic Software launcher not found; build with "
        "`make -C SheepShaver guest-tools-launcher` or pass --launcher / --guest-tools-template")


def _fetch_archive(package: Package, work: Path, *, cache_dir: Path | None = None,
                   progress=None) -> Path:
    if not package.sha256:
        raise catalog.CatalogError(f"{package.title}: missing pinned sha256")
    archive_name = package.url.rsplit("/", 1)[-1]

    def _run_download(target: Path) -> None:
        try:
            if progress is not None:
                catalog._download(package.url, target, progress=progress)
            else:
                catalog._download(package.url, target)
        except Exception as exc:
            raise catalog.CatalogError(f"{package.title}: download failed: {exc}") from exc

    if cache_dir is None:
        archive = work / archive_name
        _run_download(archive)
        if progress:
            progress("verify")
        measured = catalog._sha256_file(archive)
        if measured != package.sha256:
            raise catalog.CatalogError(
                f"{package.title}: checksum mismatch (expected {package.sha256}, got {measured})")
        return archive

    downloads_dir = Path(cache_dir) / "classic-software-downloads"
    downloads_dir.mkdir(parents=True, exist_ok=True)
    cached = downloads_dir / f"{package.id}-{package.sha256[:12]}-{archive_name}"
    if cached.is_file() and catalog._sha256_file(cached) == package.sha256:
        if progress:
            progress("cache-hit")
        return cached

    # Unique per-call partial prevents concurrent downloads of the same archive
    # from clobbering each other and cleans up on failure or SIGTERM cancellation.
    fd, partial_name = tempfile.mkstemp(
        prefix=f".{cached.name}.", suffix=".partial", dir=downloads_dir)
    os.close(fd)
    partial = Path(partial_name)
    try:
        _run_download(partial)
        if progress:
            progress("verify")
        measured = catalog._sha256_file(partial)
        if measured != package.sha256:
            raise catalog.CatalogError(
                f"{package.title}: checksum mismatch (expected {package.sha256}, got {measured})")
        os.replace(partial, cached)
    finally:
        if partial.exists():
            partial.unlink()
    return cached


def _prepare_package(package: Package, work: Path, payload: Path, *,
                     cache_dir: Path | None = None, progress=None) -> str:
    if not package.selectable or package.kind == "link-out":
        raise catalog.CatalogError(
            f"{package.id}: link-out entry cannot be downloaded automatically ({package.url})")
    if not package.folder or not package.app or not package.finder_identity:
        raise catalog.CatalogError(f"{package.title}: incomplete package metadata")

    if package.kind not in ("app", "control-panel", "extension", "theme"):
        raise catalog.CatalogError(f"{package.title}: unsupported package kind {package.kind!r}")

    archive = _fetch_archive(package, work, cache_dir=cache_dir, progress=progress)

    # Cached downloads are prefixed with `<id>-<sha12>-<archive_name>` so different
    # packages never collide in the shared download cache. Flat archives without an
    # internal wrapper folder (such as iCab305_PPC_E.sit) cause `unar` to name its
    # synthetic output folder after the archive filename stem, so unpack through a
    # work-local link carrying the original upstream filename.
    original_archive_name = package.url.rsplit("/", 1)[-1]
    unpack_input = archive
    if archive.name != original_archive_name:
        unpack_input = work / original_archive_name
        try:
            os.link(archive, unpack_input)
        except OSError:
            shutil.copy2(archive, unpack_input)

    if progress:
        progress("prepare")
    extracted = work / "extracted"
    extracted.mkdir()
    folder = software_stage._unpack(unpack_input, extracted)
    if folder != extracted / package.folder or folder.is_symlink():
        raise software_stage.StageError(f"{package.title}: unexpected archive layout")

    if package.subpath is not None:
        target_dir = folder / package.subpath
        if (target_dir.is_symlink() or not target_dir.is_dir()
                or not target_dir.resolve().is_relative_to(folder.resolve())):
            raise software_stage.StageError(
                f"{package.title}: missing expected subfolder {package.subpath!r}")
    else:
        target_dir = folder

    if package.kind in ("control-panel", "extension", "theme"):
        item = target_dir / package.app
        if item.is_symlink() or not item.is_file():
            raise software_stage.StageError(
                f"{package.title}: missing expected {package.kind} {package.app!r}")
        if (software_stage._finder_info(item)[:8] != package.finder_identity
                or not software_stage._resource_fork_bytes(item)):
            raise software_stage.StageError(
                f"{package.title}: missing {package.kind} Finder info or resource fork")
        target_name = _validate_basename(package.publish_name or package.app, package.title)
        item.rename(payload / target_name)
        # Every package on a prepared disc was explicitly selected by the user on the
        # host (Add-ons are unchecked by default in the host Software Library), so pre-
        # check them all in Get Classic Software; the guest dialog still shows restart
        # notices and lets the user uncheck any item before clicking Install.
        return "|".join(("1", package.kind, target_name, package.title,
                         package.credit, package.description))

    entries = list(software_stage._walk_tree(target_dir))
    top_names = {path.name for path, _ in entries if path.parent == target_dir}
    if package.support is not None:
        keep = {package.app, *package.support}
        if missing := keep - top_names:
            raise software_stage.StageError(
                f"{package.title}: missing package entries: {', '.join(sorted(missing))}")
    else:
        keep = None
        if package.app not in top_names:
            raise software_stage.StageError(
                f"{package.title}: missing package entries: {package.app}")

    app = target_dir / package.app
    if (app.is_symlink() or not app.is_file()
            or software_stage._finder_info(app)[:8] != package.finder_identity
            or not software_stage._resource_fork_bytes(app)):
        raise software_stage.StageError(
            f"{package.title}: missing application Finder info or resource fork")

    if keep is not None:
        for path, is_directory in entries:
            if path.parent == target_dir and path.name not in keep:
                if is_directory:
                    shutil.rmtree(path)
                else:
                    path.unlink()
    for path in target_dir.rglob(".DS_Store"):
        path.unlink()

    target_name = _validate_basename(package.publish_name or target_dir.name, package.title)
    # Extraction and publication share the destination filesystem. Renaming
    # the original tree preserves both forks and Finder metadata on all entries.
    target_dir.rename(payload / target_name)
    return "|".join(("1", "app", target_name, package.title,
                     package.credit, package.description))


def _disc_read_me(packages: Sequence[Package]) -> bytes:
    lines = [
        "SheepStation Classic Software",
        "",
        "Double-click \"Get Classic Software\" to install the selected software",
        "onto your Mac OS 9 startup disk.",
        "",
        "Control panels and extensions require a restart after installation.",
        "",
        "Included on this disc:",
    ]
    for pkg in packages:
        lines.append(f"- {pkg.title} ({pkg.kind}) - {pkg.credit} [{pkg.license}]")
        lines.append(f"  {pkg.description}")
    lines.append("")
    lines.append("Prepared by SheepStation on your host Mac.")
    return ("\r".join(lines) + "\r").encode("mac_roman")


def _publish(payload: Path, destination: Path) -> None:
    # A plain POSIX rename can replace a concurrent caller's empty directory.
    # Darwin's exclusive rename publishes the finished tree in one operation.
    rename_exclusive = ctypes.CDLL(None, use_errno=True).renamex_np
    rename_exclusive.argtypes = (ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint)
    rename_exclusive.restype = ctypes.c_int
    if rename_exclusive(os.fsencode(payload), os.fsencode(destination), RENAME_EXCL):
        code = ctypes.get_errno()
        raise OSError(code, os.strerror(code), destination)


def prepare(
    destination: Path,
    *,
    ids: Sequence[str] | None = None,
    cache_dir: Path | None = None,
    launcher: Path | None = None,
    guest_tools_template: Path | None = None,
    progress=None,
) -> Path:
    """Publish verified Classic Software packages and their index at a new path.

    When `launcher` or `guest_tools_template` is given, builds a self-contained
    disc tree (`Get Classic Software`, `Classic Software Payload/`, `Read Me`).
    Otherwise publishes the backward-compatible payload folder directly.
    """
    if sys.platform != "darwin":
        raise software_stage.StageError("preparing Classic Software requires macOS")
    destination = Path(destination).expanduser().absolute()
    if os.path.lexists(destination):
        raise FileExistsError(f"destination already exists: {destination}")
    if launcher is not None and guest_tools_template is not None:
        raise software_stage.StageError(
            "specify at most one of launcher or guest_tools_template")
    if launcher is not None:
        launcher = Path(launcher).expanduser()
        if not launcher.is_file():
            raise software_stage.StageError(f"launcher not found: {launcher}")
    if guest_tools_template is not None:
        guest_tools_template = Path(guest_tools_template).expanduser()
        if not guest_tools_template.is_file():
            raise software_stage.StageError(
                f"guest-tools template not found: {guest_tools_template}")

    selected = _resolve_packages(ids)
    software_stage._require("unar")

    with tempfile.TemporaryDirectory(prefix=".sheep-classic-software-",
                                     dir=destination.parent) as temp:
        work = Path(temp)
        disc_mode = launcher is not None or guest_tools_template is not None
        if disc_mode:
            disc_root = work / "disc"
            disc_root.mkdir()
            payload = disc_root / PAYLOAD_DIR_NAME
            payload.mkdir()
            launcher_dest = disc_root / LAUNCHER_NAME
            if launcher is not None:
                _write_macbinary_app(launcher.read_bytes(), launcher_dest)
            else:
                _extract_launcher_from_template(guest_tools_template, launcher_dest)
            read_me_dest = disc_root / READ_ME_NAME
            _write_classic_file(read_me_dest, _disc_read_me(selected), b"", TEXT_FINDER_INFO)
            os.utime(launcher_dest, (_DETERMINISTIC_MTIME, _DETERMINISTIC_MTIME))
            os.utime(read_me_dest, (_DETERMINISTIC_MTIME, _DETERMINISTIC_MTIME))
            publish_root = disc_root
        else:
            payload = work / "payload"
            payload.mkdir()
            publish_root = payload

        rows = [INDEX_HEADER]
        total_packages = len(selected)
        for number, package in enumerate(selected):
            package_work = work / str(number)
            package_work.mkdir()
            pkg_progress = (
                progress.for_item(package.title, number + 1, total_packages)
                if hasattr(progress, "for_item") else progress
            )
            try:
                rows.append(_prepare_package(
                    package, package_work, payload, cache_dir=cache_dir, progress=pkg_progress))
            except (catalog.CatalogError, software_stage.StageError, ValueError, RuntimeError,
                    OSError, subprocess.CalledProcessError) as exc:
                if isinstance(exc, OSError):
                    if str(exc) == "cancelled":
                        raise
                    # Host-global filesystem/storage failures (disk full, read-only volume,
                    # permission denied) are not package-specific and must not trigger
                    # "Continue Without <Item>" recovery in the app.
                    if exc.errno in {
                        errno.ENOSPC, errno.EDQUOT, errno.EROFS, errno.EACCES, errno.EPERM,
                    }:
                        raise
                detail = (exc.stderr or "").strip() or str(exc) if isinstance(
                    exc, subprocess.CalledProcessError) else str(exc)
                prefix = f"{package.title}: "
                if not detail.startswith(prefix):
                    raise software_stage.StageError(f"{prefix}{detail}") from exc
                raise
        index_path = payload / INDEX_NAME
        index_path.write_bytes(("\r".join(rows) + "\r").encode("mac_roman"))
        os.utime(index_path, (_DETERMINISTIC_MTIME, _DETERMINISTIC_MTIME))
        _publish(publish_root, destination)

    return destination


def stage(
    ids: Sequence[str],
    *,
    cache_dir: Path | None = None,
    launcher: Path | None = None,
    guest_tools_template: Path | None = None,
    volume_name: str | None = None,
    renamed: list | None = None,
    progress=None,
) -> tuple[Path, bool, media.MediaInfo]:
    """Prepare a self-contained Classic Software disc and stage it as mountable media."""
    resolved_launcher, resolved_template = _resolve_launcher(
        launcher=launcher, guest_tools_template=guest_tools_template)
    _resolve_packages(ids)
    cache = Path(cache_dir).expanduser() if cache_dir is not None else DEFAULT_STAGE_CACHE
    cache.mkdir(parents=True, exist_ok=True)
    effective_volume = volume_name or DEFAULT_VOLUME_NAME

    with tempfile.TemporaryDirectory(prefix=".sheep-classic-stage-", dir=cache) as temp:
        disc_dir = Path(temp) / DEFAULT_VOLUME_NAME
        prepare(
            disc_dir,
            ids=ids,
            cache_dir=cache,
            launcher=resolved_launcher,
            guest_tools_template=resolved_template,
            progress=progress,
        )
        staged_path, cached = software_stage.stage(
            disc_dir,
            cache_dir=cache,
            volume_name=effective_volume,
            renamed=renamed,
            progress=progress,
        )
    info = media.inspect(staged_path)
    return staged_path, cached, info


def _format_size(size_bytes: int | None) -> str:
    if size_bytes is None:
        return "-"
    if size_bytes >= 1024 * 1024:
        return f"{size_bytes / (1024 * 1024):.1f} MB"
    return f"{size_bytes / 1024:.0f} KB"


def cmd_list(args: argparse.Namespace) -> int:
    entries = catalog_entries()
    if args.json:
        print(json.dumps(entries))
        return 0
    header = f"{'ID':<26} {'KIND':<14} {'DEFAULT':<8} {'SIZE':>8}  {'TITLE':<26} {'SOURCE'}"
    print(header)
    print("-" * len(header))
    for item in entries:
        default_label = (
            "yes" if item["default_selected"]
            else ("no" if item["selectable"] else "link-out")
        )
        print(
            f"{item['id']:<26} {item['kind']:<14} {default_label:<8} "
            f"{_format_size(item['size_bytes']):>8}  {item['title']:<26} {item['source']}"
        )
    return 0


def cmd_prepare(args: argparse.Namespace) -> int:
    _install_progress_cancel_handler(args.progress_json)
    try:
        destination = prepare(
            args.destination,
            ids=args.ids,
            cache_dir=args.cache_dir,
            launcher=args.launcher,
            guest_tools_template=args.guest_tools_template,
            progress=_progress_reporter(args.progress_json),
        )
    except (catalog.CatalogError, software_stage.StageError, ValueError, RuntimeError,
            OSError, subprocess.CalledProcessError) as exc:
        detail = (exc.stderr or "").strip() or str(exc) if isinstance(
            exc, subprocess.CalledProcessError) else str(exc)
        print(f"sheep classic-software prepare: {detail}", file=sys.stderr)
        return 1
    print(destination)
    return 0


def cmd_stage(args: argparse.Namespace) -> int:
    _install_progress_cancel_handler(args.progress_json)
    renamed: list = []
    try:
        staged_path, cached, info = stage(
            args.ids,
            cache_dir=args.cache_dir,
            launcher=args.launcher,
            guest_tools_template=args.guest_tools_template,
            volume_name=args.volume_name,
            renamed=renamed,
            progress=_progress_reporter(args.progress_json),
        )
    except (catalog.CatalogError, software_stage.StageError, media.MediaError, ValueError,
            RuntimeError, OSError, subprocess.CalledProcessError) as exc:
        detail = (exc.stderr or "").strip() or str(exc) if isinstance(
            exc, subprocess.CalledProcessError) else str(exc)
        print(f"sheep classic-software stage: {detail}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps({
            "path": str(staged_path),
            "volume": info.volume,
            "cached": cached,
            "kind": info.kind,
            "renamed": renamed,
        }))
    else:
        print(f"staged '{info.volume}' -> {staged_path} ({'cached' if cached else 'built'})")
    return 0


def add_commands(parser: argparse.ArgumentParser) -> None:
    commands = parser.add_subparsers(dest="classic_software_cmd", required=True)

    list_cmd = commands.add_parser("list", help="list the Classic Software catalog")
    list_cmd.add_argument("--json", action="store_true", help="machine-readable JSON array")
    list_cmd.set_defaults(func=cmd_list)

    prep_cmd = commands.add_parser("prepare", help="download and prepare the Classic Software folder")
    prep_cmd.add_argument("destination", type=Path, help="new folder inside an existing directory")
    prep_cmd.add_argument("--ids", nargs="+", metavar="ID",
                          help="package IDs to include (default: default-selected apps)")
    prep_cmd.add_argument("--cache-dir", type=Path,
                          help="cache verified downloads under <cache-dir>/classic-software-downloads")
    prep_launcher = prep_cmd.add_mutually_exclusive_group()
    prep_launcher.add_argument("--launcher", type=Path,
                               help="MacBinary Get Classic Software app to build a self-contained disc")
    prep_launcher.add_argument("--guest-tools-template", type=Path,
                               help="guest-tools template image to extract Get Classic Software from")
    prep_cmd.add_argument("--progress-json", action="store_true",
                          help="emit versioned JSON-lines progress on stderr")
    prep_cmd.set_defaults(func=cmd_prepare)

    stage_cmd = commands.add_parser(
        "stage", help="build a self-contained Classic Software disc image")
    stage_cmd.add_argument("--ids", nargs="+", metavar="ID", required=True,
                           help="package IDs to include on the disc")
    stage_cmd.add_argument("--cache-dir", type=Path,
                           help=f"cache location (default: {DEFAULT_STAGE_CACHE})")
    stage_launcher = stage_cmd.add_mutually_exclusive_group()
    stage_launcher.add_argument("--launcher", type=Path,
                                help="MacBinary Get Classic Software app")
    stage_launcher.add_argument("--guest-tools-template", type=Path,
                                help="guest-tools template image containing Get Classic Software")
    stage_cmd.add_argument("--volume-name",
                           help=f"volume name to stamp (default: {DEFAULT_VOLUME_NAME})")
    stage_cmd.add_argument("--json", action="store_true", help="machine-readable StagedMedia JSON")
    stage_cmd.add_argument("--progress-json", action="store_true",
                           help="emit versioned JSON-lines progress on stderr")
    stage_cmd.set_defaults(func=cmd_stage)


def main() -> int:
    parser = argparse.ArgumentParser(prog="classic-software")
    add_commands(parser)
    args = parser.parse_args()
    try:
        return args.func(args)
    except KeyboardInterrupt:
        print("\nsheep classic-software: interrupted", file=sys.stderr)
        return 130


if __name__ == "__main__":
    sys.exit(main())
