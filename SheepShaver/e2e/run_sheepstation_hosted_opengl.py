#!/usr/bin/env python3
"""End-to-end SheepStation Display Hosted OpenGL & Guest Tools matrix (W2).

Verifies on private clones of quake3-installed.dsk (never touching the canonical
fixture):
  1. Guest Tools v13 & standalone Hosted OpenGL Setup.iso lifecycle on
     SheepStation Display (NS_SHEEPSTATION_DISPLAY=1, ROM v02.28):
     - Interrupted staging recovery (OpenGLSpikeStage -> offline HFS+ & Rust
       open_gl_startup_library check -> Guest Tools Install Hosted OpenGL).
     - Install via Guest Tools v13 disc (ATI extensions present) and via
       standalone Hosted OpenGL Setup.iso recovery disc (ATI extensions disabled),
       plus SheepStation Rust managed-launcher integration test (--ignored).
     - Repeat-install (exchange-forks=unchanged).
     - Restore & repeat-restore (Restore Apple OpenGL).
     - Cold-boot restored Apple OpenGL check (NS_OPENGL_SPIKE=0, VM on & off).
     - Damaged-backup refusal (guest Restore Apple OpenGL refusal + host Rust
       open_gl_startup_library refusal, active library preserved).
     - Routine Guest Tools v12 -> v13 wizard update leaving OpenGLLibrary
       untouched (Hosted OpenGL Preview unchecked by default).
  2. SheepStation Display rendering, mode/depth guards, and 3D applications
     across ROM v02.28 x (VM on & VM off) x (ATI present & ATI disabled):
     - DisplayNodeProbe (NameRegistry SheepStation,Display + caps witness)
     - OpenGLTexturedProbe (6 swaps, 0 rejects)
     - OpenGLFrontProbe (glFinish / glFlush front-buffer witness, 0 swaps)
     - OpenGLModeProbe (stale drawable invalidation on aglSwapBuffers,
       aglUpdateContext, and aglSetDrawable across 800x600 <-> 640x480 mode
       switches; non-32-bit 16bpp explicit refusal; post-teardown QuickDraw
       PaintRect + CopyBits repaint + BAR0 readback)
     - GLTron 0.70 (menu -> lit race scene -> clean quit to Finder, 0 rejects)
     - CINEBENCH 2003 OpenGL HW-L (active 3D viewport + score -> clean quit,
       0 rejects)
     - Quake III Arena demo001 (1,346 frames, scene_content_tiles >= 4,
       0 rejects)
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
from typing import Any

from PIL import Image, ImageChops

E2E_DIR = Path(__file__).resolve().parent
SHEEPSHAVER_DIR = E2E_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent
TOOLS_DIR = SHEEPSHAVER_DIR / "tools"
for _entry in (TOOLS_DIR, TOOLS_DIR / "core", TOOLS_DIR / "diagnostics"):
    if str(_entry) not in sys.path:
        sys.path.insert(0, str(_entry))

from sheeplib.dumps import dumps_root  # noqa: E402

import ns_hfs_disk_receipt as plus  # noqa: E402
from sheeplib import hfsplus_rom  # noqa: E402

from run_ati_pixel_witness import build_testout_disk, read_testout_journal  # noqa: E402
from run_display_baseline import ensure_guest_mode, prepare_vm_off_seed  # noqa: E402
from run_quake3_demo import (  # noqa: E402
    HOST_SUMMARY,
    SHEEPSTATION_DISPLAY_ENV,
    SHEEPSTATION_OF_WITNESS,
    STANDARD_DISPLAY_PROFILE,
    STANDARD_SCANOUT,
    host_swaps,
    scene_content_tiles,
    wait_for_desktop_or_aaud as wait_for_desktop,
)
from sse2e import (  # noqa: E402
    failure_bundle,
    fast_path,
    finder,
    guards,
    native_nvram,
    newworld,
    observe,
    rpc,
    uidump,
    vm_policy,
    volumes,
    waits,
)
from sse2e.driver import UiDriver  # noqa: E402
from sse2e.session import GuestSession, clone_disk, file_sha256  # noqa: E402

RETRO68_IMAGE = (
    "ghcr.io/autc04/retro68@"
    "sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
)
CANONICAL_FIXTURE = Path(
    "/Users/Shared/macemu/workloads/quake3-demo/fixture/quake3-installed.dsk"
)
CANONICAL_SIZE = 7794071040
CANONICAL_MTIME_NS = 1797628621784963602
CANONICAL_SHA256 = "3b63bc5f7ab9605fb6cd479204f7addfead3d063eb20d7b8603a79957f82983f"

APPLE_OPENGL_FORKS = (
    "cea05c5980ac6e98164af5e71334cf4b2576128182b655076553ff154d8c0d13",
    "764a75ff0f6588b0c48a60a542524353756fe66e1d2cccdaaee68b615bb92000",
)
HOSTED_OPENGL_FORKS = (
    "e10697354ea82f4443c85149084af57be784689927fcac6cee8cbca7f35747ba",
    "f973402ae80bc6f4c9df68175a000c7dd961496061a78d6bc1b90f376eaeacec",
)

CLASSIC_BENCH_CDR = Path(
    "/Users/Shared/macemu/workloads/quake3-demo/gl-spike.q4PrHt/no-ati.G46MYh/ClassicBench.cdr"
)
GLTRON_STOCK_DMG = Path(
    "/Users/Shared/macemu/workloads/quake3-demo/gl-spike.q4PrHt/no-ati.G46MYh/strict/GLTronStock.dmg"
)
GUEST_TOOLS_DISC = SHEEPSHAVER_DIR / "build" / "guest-tools" / "sheepstation-guest-tools.img"
HOSTED_OPENGL_SETUP_ISO = (
    SHEEPSHAVER_DIR / "build" / "hosted-opengl-setup" / "Hosted OpenGL Setup.iso"
)
TESTBENCH_BUILD = SHEEPSHAVER_DIR / "build" / "guest-testbench"
UNHANDLED_RE = re.compile(
    r"^\[OPENGL-STARTUP\] unhandled selector=(\d+) name=(\S+)", re.M
)


def _load_exact_lease_identity():
    script = TOOLS_DIR / "guest-file-mapping-probe" / "run_acceptance.py"
    spec = importlib.util.spec_from_file_location("_gfm_acceptance_w2_gl", script)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"cannot load exact_lease_identity from {script}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod.exact_lease_identity


EXACT_LEASE_IDENTITY = _load_exact_lease_identity()


def verify_live_exact_lease(run_dir: Path, start_floor: int) -> dict[str, Any]:
    emu_pid, start_token = EXACT_LEASE_IDENTITY(run_dir)
    start_ts = int(start_token.split(":", 1)[0])
    if start_ts < start_floor:
        raise RuntimeError(f"FATAL-HARNESS: stale lease start={start_ts} < floor={start_floor}")
    os.kill(emu_pid, 0)
    return {"emu_pid": emu_pid, "start_token": start_token, "rundir": str(run_dir)}


def _terminate_bound_lease_if_unclean(
    guest: Any,
    exact_lease: dict[str, Any] | None,
    outcome: dict[str, Any] | None,
    start_floor: int,
) -> None:
    """Terminate only our own bound-lease wrapper/emulator pair on timeout or exception."""
    if outcome is not None and outcome.get("powerdown"):
        return
    lease_obj = getattr(guest, "lease_identity", None)
    run_dir_text = (
        exact_lease.get("rundir")
        if exact_lease and exact_lease.get("rundir")
        else getattr(lease_obj, "rundir_text", None)
        or (str(lease_obj.run_dir) if getattr(lease_obj, "run_dir", None) else None)
    )
    if not run_dir_text:
        return
    lease_file = Path(run_dir_text).parents[1] / "lease"
    if not lease_file.is_file():
        return
    lkv = newworld.key_value_file(lease_file)
    if lkv.get("rundir") != run_dir_text:
        return
    start_raw = lkv.get("start", "")
    if not start_raw.isdigit() or int(start_raw) < start_floor:
        return
    for key in ("emu_pid", "wrapper_pid"):
        raw_pid = lkv.get(key, "")
        if raw_pid.isdigit() and int(raw_pid) > 1:
            try:
                os.kill(int(raw_pid), signal.SIGTERM)
            except OSError:
                pass
    time.sleep(0.8)
    subprocess.run([str(TOOLS_DIR / "ss-reap.sh")], capture_output=True)


def binary_build_id(binary_path: Path, launch_path: Path) -> str:
    if launch_path.is_file():
        kv = newworld.key_value_file(launch_path)
        bid = kv.get("binary_build_id", "")
        if bid.startswith("macho-loaded-v1:"):
            return bid
    proc = subprocess.run(
        [str(TOOLS_DIR / "core" / "build-identity"), str(binary_path)],
        capture_output=True,
        text=True,
        check=True,
    )
    return proc.stdout.strip().split()[0]


def verify_canonical_fixture(*, check_sha: bool = False) -> dict[str, Any]:
    st = CANONICAL_FIXTURE.stat()
    if st.st_size != CANONICAL_SIZE or st.st_mtime_ns != CANONICAL_MTIME_NS:
        raise RuntimeError(
            f"FATAL: canonical fixture stat changed! size={st.st_size} mtime_ns={st.st_mtime_ns}"
        )
    out: dict[str, Any] = {
        "path": str(CANONICAL_FIXTURE),
        "size": st.st_size,
        "mtime_ns": st.st_mtime_ns,
    }
    if check_sha:
        sha = file_sha256(CANONICAL_FIXTURE)
        if sha != CANONICAL_SHA256:
            raise RuntimeError(f"FATAL: canonical fixture sha256 mismatch: {sha}")
        out["sha256"] = sha
    return out


def inspect_hfs_opengl_state(disk_path: Path) -> dict[str, Any]:
    """Read OpenGLLibrary forks, setup logs, and Guest Tools receipt offline (never mounted)."""
    reader = plus.Reader(disk_path)
    try:
        partition = reader.read(6 * 512, 512)
        if partition[:2] != b"PM":
            raise RuntimeError(f"{disk_path}: expected APM partition map at block 6")
        start, blocks = struct.unpack_from(">II", partition, 8)
        volume = hfsplus_rom.RomVolume(reader, start, blocks)
        blessed = struct.unpack_from(">I", reader.read(volume.base + 1024, 512), 92)[0]
        inventory = volume.catalog_inventory()
        top = next(item for item in inventory if item["cnid"] == blessed)["path"]
        libs: dict[str, list[str]] = {}
        texts: dict[str, str] = {}
        ati_active = 0
        ati_disabled = 0
        backup_dir_exists = False
        for item in inventory:
            path = item["path"]
            if path == f"{top}/OpenGL Spike Backup" and item["type"] == "folder":
                backup_dir_exists = True
            if item["type"] != "file" or not path.startswith(top + "/"):
                continue
            rel = path[len(top) + 1 :]
            name = item["name"]
            if rel.startswith("Extensions/") and (
                name.startswith("ATI ") or name == "OpenGLRendererATI"
            ):
                ati_active += 1
            elif rel.startswith("Extensions (Disabled)/") and (
                name.startswith("ATI ") or name == "OpenGLRendererATI"
            ):
                ati_disabled += 1
            if name not in (
                "OpenGLLibrary",
                "Hosted OpenGL Install Log",
                "Hosted OpenGL Restore Log",
                "SheepStation Tools Receipt",
            ):
                continue
            raw = item["recordSpan"].raw
            key_len = struct.unpack_from(">H", raw)[0]
            value = 2 + key_len + (key_len & 1)
            forks: list[bytes] = []
            for fork_type, offset in ((0, 88), (255, 168)):
                fork = hfsplus_rom.parse_fork(raw, value + offset)
                if fork.logical_size > 4 * 1024 * 1024:
                    raise RuntimeError(f"unexpected large fork {rel}: {fork.logical_size}")
                resolved = volume.resolve_fork(fork, item["cnid"], fork_type)
                forks.append(volume.read_fork(resolved, name))
            if name == "OpenGLLibrary":
                libs[rel] = [hashlib.sha256(fk).hexdigest() for fk in forks]
            else:
                texts[rel] = forks[0].decode("mac_roman", errors="replace")
        return {
            "system_folder": top,
            "backup_dir_exists": backup_dir_exists,
            "libraries": libs,
            "texts": texts,
            "ati_active_count": ati_active,
            "ati_disabled_count": ati_disabled,
        }
    finally:
        reader.close()


STOCK_PROBE_C = r"""
#include <stdint.h>
#include <string.h>
#include "testbench_io.h"
#include "agl_abi.h"

typedef int32_t NsOSStatus;
typedef struct RegEntryID { uint32_t contents[4]; } RegEntryID;
typedef uint32_t RegPropertyValueSize;
extern NsOSStatus RegistryEntryIDInit(RegEntryID *id);
extern NsOSStatus RegistryEntryIDDispose(RegEntryID *id);
extern NsOSStatus RegistryCStrEntryLookup(const RegEntryID *searchPointID,
                                          const char *pathName,
                                          RegEntryID *foundEntry);
extern NsOSStatus RegistryPropertyGetSize(const RegEntryID *entryID,
                                          const char *propertyName,
                                          RegPropertyValueSize *propertySize);
extern NsOSStatus RegistryPropertyGet(const RegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      RegPropertyValueSize *propertySize);

int main(void)
{
    gt_init_toolbox();
    TbLog journal;
    if (!tb_log_open(&journal, "opengl_stock.txt", 1))
        return 1;
    const UInt32 bridge = *(volatile const UInt32 *)(uintptr_t)0x28e0;
    tb_log_line(&journal, "entry-word=%08lx", (unsigned long)bridge);

    RegEntryID video;
    char model[64] = {0};
    RegPropertyValueSize sz = 0;
    (void)RegistryEntryIDInit(&video);
    if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &video) == noErr &&
        RegistryPropertyGetSize(&video, "model", &sz) == noErr && sz > 0 && sz < sizeof(model)) {
        (void)RegistryPropertyGet(&video, "model", model, &sz);
        model[sz < sizeof(model) ? sz : sizeof(model) - 1] = '\0';
    }
    (void)RegistryEntryIDDispose(&video);
    tb_log_line(&journal, "display-model=%s", model[0] ? model : "missing");

    AglApi api;
    const Boolean loaded = agl_load_api(&api);
    tb_log_line(&journal, "shared-library=%d", (int)loaded);
    unsigned count = 0;
    Boolean saw_software = false;
    if (loaded) {
        AGLDevice device = GetMainDevice();
        AGLRendererInfo first = api.aglQueryRendererInfo(&device, 1);
        for (AGLRendererInfo renderer = first; renderer && count < 16;
             renderer = api.aglNextRendererInfo(renderer), ++count) {
            GLint id = 0;
            GLint accelerated = -1;
            (void)api.aglDescribeRenderer(renderer, AGL_RENDERER_ID, &id);
            (void)api.aglDescribeRenderer(renderer, AGL_ACCELERATED, &accelerated);
            tb_log_line(&journal, "renderer=%08lx accelerated=%ld",
                        (unsigned long)id, (long)accelerated);
            if (accelerated == 0)
                saw_software = true;
        }
        if (first)
            api.aglDestroyRendererInfo(first);
        agl_unload_api(&api);
    }
    const Boolean ok = !bridge && strcmp(model, "SheepStation,Display") == 0 &&
                       loaded && count > 0 && saw_software;
    tb_log_line(&journal, "stock=%s", ok ? "pass" : "fail");
    tb_log_close(&journal);
    return ok ? 0 : 1;
}
"""

LIFECYCLE_PREP_C = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "testbench_io.h"

static Boolean read_cmd(char *out, size_t cap)
{
    FSSpec spec;
    short vref = 0;
    size_t len = 0;
    out[0] = '\0';
    if (!tb_find_named_volume("TestOut", &vref) ||
        FSMakeFSSpec(vref, 2L, "\plifecycle_cmd.txt", &spec) != noErr ||
        gt_read_file_text(&spec, out, cap, &len) != noErr) {
        return false;
    }
    while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == '\n' ||
                       out[len - 1] == ' ' || out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    return out[0] != '\0';
}

static OSErr write_v12_receipt(void)
{
    short vref = 0;
    long pref_dir = 0;
    FSSpec spec;
    short ref = 0;
    const char receipt[] =
        "SHEEPSTATION-TOOLS-RECEIPT/1\r"
        "DISC_VERSION=12\r"
        "TOOLS_DIGEST=1111111111111111111111111111111111111111111111111111111111111111\r"
        "DISPLAY_SIG=800x600x1\r";
    long count = (long)(sizeof(receipt) - 1);
    OSErr err = FindFolder(-32768, kPreferencesFolderType, true, &vref, &pref_dir);
    if (err != noErr)
        return err;
    err = FSMakeFSSpec(vref, pref_dir, "\pSheepStation Tools Receipt", &spec);
    if (err == noErr)
        (void)FSpDelete(&spec);
    err = FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript);
    if (err != noErr)
        return err;
    err = FSpOpenDF(&spec, fsRdWrPerm, &ref);
    if (err != noErr)
        return err;
    err = FSWrite(ref, &count, receipt);
    (void)FSClose(ref);
    if (err != noErr)
        return err;
    return FlushVol(NULL, vref);
}

static OSErr corrupt_backup(void)
{
    short sys_vref = 0;
    long sys_dir = 0;
    CInfoPBRec pb;
    FSSpec backup;
    short ref = 0;
    const char bad[] = "DAMAGED-BACKUP-NOT-APPLE-PEF-HEADER-0123456789";
    long count = (long)(sizeof(bad) - 1);
    OSErr err = FindFolder(-32768, kSystemFolderType, false, &sys_vref, &sys_dir);
    if (err != noErr)
        return err;
    memset(&pb, 0, sizeof(pb));
    Str255 dir_name;
    gt_cstr_to_pstr("OpenGL Spike Backup", dir_name);
    pb.dirInfo.ioVRefNum = sys_vref;
    pb.dirInfo.ioDrDirID = sys_dir;
    pb.dirInfo.ioNamePtr = dir_name;
    err = PBGetCatInfoSync(&pb);
    if (err != noErr || (pb.dirInfo.ioFlAttrib & 0x10) == 0)
        return err ? err : dirNFErr;
    err = FSMakeFSSpec(sys_vref, pb.dirInfo.ioDrDirID, "\pOpenGLLibrary", &backup);
    if (err != noErr)
        return err;
    err = FSpOpenDF(&backup, fsRdWrPerm, &ref);
    if (err != noErr)
        return err;
    err = SetFPos(ref, fsFromStart, 0);
    if (err == noErr)
        err = FSWrite(ref, &count, bad);
    if (err == noErr)
        err = SetEOF(ref, count);
    (void)FSClose(ref);
    if (err != noErr)
        return err;
    return FlushVol(NULL, sys_vref);
}

int main(void)
{
    gt_init_toolbox();
    TbLog journal;
    if (!tb_log_open(&journal, "lifecycle_prep.txt", 1))
        return 1;
    char cmd[64];
    if (!read_cmd(cmd, sizeof(cmd))) {
        tb_log_line(&journal, "cmd=missing result=fail");
        tb_log_close(&journal);
        return 1;
    }
    OSErr err = paramErr;
    if (strcmp(cmd, "write_v12_receipt") == 0)
        err = write_v12_receipt();
    else if (strcmp(cmd, "corrupt_backup") == 0)
        err = corrupt_backup();
    tb_log_line(&journal, "cmd=%s err=%d result=%s", cmd, (int)err, err == noErr ? "pass" : "fail");
    tb_log_close(&journal);
    return err == noErr ? 0 : 1;
}
"""

MODE_PROBE_C = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "testbench_io.h"
#include "agl_abi.h"

typedef int32_t NsOSStatus;
typedef struct RegEntryID { uint32_t contents[4]; } RegEntryID;
typedef uint32_t RegPropertyValueSize;
extern NsOSStatus RegistryEntryIDInit(RegEntryID *id);
extern NsOSStatus RegistryEntryIDDispose(RegEntryID *id);
extern NsOSStatus RegistryCStrEntryLookup(const RegEntryID *searchPointID,
                                          const char *pathName,
                                          RegEntryID *foundEntry);
extern NsOSStatus RegistryPropertyGetSize(const RegEntryID *entryID,
                                          const char *propertyName,
                                          RegPropertyValueSize *propertySize);
extern NsOSStatus RegistryPropertyGet(const RegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      RegPropertyValueSize *propertySize);

extern pascal short HasDepth(GDHandle gd, short depth, short whichFlags, short flags);
extern pascal OSErr SetDepth(GDHandle gd, short depth, short whichFlags, short flags);

typedef GLboolean (*FnAglUpdateContext)(AGLContext ctx);

enum {
    kAglBadDrawable = 10005,
    kBar0Base = 0x81000000u
};

static void pump_events(unsigned ticks)
{
    const UInt32 deadline = TickCount() + ticks;
    while ((SInt32)(deadline - TickCount()) > 0) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 1, NULL) && ev.what == updateEvt) {
            WindowPtr w = (WindowPtr)ev.message;
            BeginUpdate(w);
            EndUpdate(w);
        }
    }
}

static Boolean wait_screen_width(WindowPtr win, ConstStr255Param title, short want_w, unsigned max_ticks)
{
    SetWTitle(win, title);
    const UInt32 deadline = TickCount() + max_ticks;
    while ((SInt32)(deadline - TickCount()) > 0) {
        pump_events(4);
        GDHandle gd = GetMainDevice();
        if (gd && *gd && (*gd)->gdPMap && *((*gd)->gdPMap)) {
            Rect b = (*((*gd)->gdPMap))->bounds;
            if ((b.right - b.left) == want_w) {
                pump_events(20);
                return true;
            }
        }
    }
    return false;
}

static uint32_t read_bar0_pixel(int screen_x, int screen_y)
{
    GDHandle gd = GetMainDevice();
    if (!gd || !*gd || !(*gd)->gdPMap || !*((*gd)->gdPMap))
        return 0xffffffffu;
    PixMapPtr pm = *((*gd)->gdPMap);
    const uint32_t pitch = (uint32_t)(pm->rowBytes & 0x3fff);
    volatile const uint32_t *px = (volatile const uint32_t *)(uintptr_t)(
        kBar0Base + (uint32_t)screen_y * pitch + (uint32_t)screen_x * 4u
    );
    return *px & 0x00ffffffu;
}

int main(void)
{
    short has16 = 0;
    short has32 = 0;
    gt_init_toolbox();
    TbLog journal;
    if (!tb_log_open(&journal, "opengl_mode_probe.txt", 1))
        return 1;
    tb_log_line(&journal, "app-entry");

    RegEntryID video;
    char model[64] = {0};
    uint32_t caps[4] = {0};
    RegPropertyValueSize sz = 0;
    (void)RegistryEntryIDInit(&video);
    if (RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", &video) == noErr) {
        if (RegistryPropertyGetSize(&video, "model", &sz) == noErr && sz > 0 && sz < sizeof(model))
            (void)RegistryPropertyGet(&video, "model", model, &sz);
        sz = sizeof(caps);
        (void)RegistryPropertyGet(&video, "SheepStation,display-caps", caps, &sz);
    }
    (void)RegistryEntryIDDispose(&video);
    const Boolean of_ok = strcmp(model, "SheepStation,Display") == 0 && caps[0] == 0x53534443u;
    tb_log_line(&journal, "of-identity=%s model=%s caps-magic=%08lx",
                of_ok ? "pass" : "fail", model[0] ? model : "missing", (unsigned long)caps[0]);
    if (!of_ok)
        goto fail_early;

    AglApi api;
    FnAglUpdateContext aglUpdateContext = NULL;
    if (!agl_load_api(&api) ||
        !agl_find_tvector(api.conn, "\paglUpdateContext", (void **)&aglUpdateContext)) {
        tb_log_line(&journal, "agl-load=fail");
        agl_unload_api(&api);
        goto fail_early;
    }

    const Rect bounds = {60, 60, 188, 188};
    Rect local_all = {0, 0, 128, 128};
    WindowPtr win = NewCWindow(NULL, &bounds, "\pGLMode Init", true, documentProc,
                               (WindowPtr)-1L, false, 0);
    if (!win) {
        tb_log_line(&journal, "window=fail");
        agl_unload_api(&api);
        goto fail_early;
    }
    SetPort(win);
    pump_events(15);

    const GLint attrs[] = {
        AGL_RGBA, AGL_DOUBLEBUFFER, AGL_ACCELERATED,
        AGL_RED_SIZE, 8, AGL_GREEN_SIZE, 8, AGL_BLUE_SIZE, 8,
        AGL_DEPTH_SIZE, 16, AGL_NONE
    };
    AGLDevice dev = GetMainDevice();
    AGLPixelFormat fmt = api.aglChoosePixelFormat(&dev, 1, attrs);
    AGLContext ctx = fmt ? api.aglCreateContext(fmt, NULL) : NULL;
    if (!ctx || !api.aglSetCurrentContext(ctx) || !api.aglSetDrawable(ctx, (CGrafPtr)win)) {
        tb_log_line(&journal, "initial-bind=fail");
        goto fail_ctx;
    }
    (void)api.aglGetError();
    api.glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.aglSwapBuffers(ctx);
    GLenum err0 = api.aglGetError();
    RGBColor c0 = {0, 0, 0};
    SetPort(win);
    GetCPixel(32, 32, &c0);
    uint32_t bar0_red = read_bar0_pixel(60 + 32, 60 + 32);
    const Boolean init_ok = (err0 == 0 && c0.red == 0xffff && c0.green == 0 &&
                             c0.blue == 0 && bar0_red == 0x00ff0000u);
    tb_log_line(&journal, "initial-800x600-swap=%s err=%u bar0=%06lx",
                init_ok ? "pass" : "fail", (unsigned)err0, (unsigned long)bar0_red);
    if (!init_ok)
        goto fail_ctx;

    /* 1. Mode switch 800x600 -> 640x480 while bound: stale aglSwapBuffers must fail with 10005. */
    if (!wait_screen_width(win, "\pGLMode Await 640x480", 640, 60 * 35)) {
        tb_log_line(&journal, "switch-640x480=timeout");
        goto fail_ctx;
    }
    api.glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.aglSwapBuffers(ctx);
    GLenum stale_swap_err = api.aglGetError();
    const Boolean rebind_640 = api.aglSetDrawable(ctx, (CGrafPtr)win) != 0;
    api.glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.aglSwapBuffers(ctx);
    GLenum err_640 = api.aglGetError();
    uint32_t bar0_blue = read_bar0_pixel(60 + 32, 60 + 32);
    const Boolean stale_swap_ok = (stale_swap_err == kAglBadDrawable && rebind_640 &&
                                   err_640 == 0 && bar0_blue == 0x000000ffu);
    tb_log_line(&journal, "stale-swap-invalidation=%s stale-err=%u rebind=%d bar0=%06lx",
                stale_swap_ok ? "pass" : "fail", (unsigned)stale_swap_err,
                (int)rebind_640, (unsigned long)bar0_blue);
    if (!stale_swap_ok)
        goto fail_ctx;

    /* 2. Mode switch 640x480 -> 800x600 while bound: stale aglUpdateContext must fail with 10005. */
    if (!wait_screen_width(win, "\pGLMode Await 800x600", 800, 60 * 35)) {
        tb_log_line(&journal, "switch-800x600=timeout");
        goto fail_ctx;
    }
    GLboolean stale_upd_rc = aglUpdateContext(ctx);
    GLenum stale_upd_err = api.aglGetError();
    const Boolean rebind_800 = api.aglSetDrawable(ctx, (CGrafPtr)win) != 0;
    const Boolean stale_upd_ok = (stale_upd_rc == 0 && stale_upd_err == kAglBadDrawable && rebind_800);
    tb_log_line(&journal, "stale-update-invalidation=%s rc=%d err=%u rebind=%d",
                stale_upd_ok ? "pass" : "fail", (int)stale_upd_rc,
                (unsigned)stale_upd_err, (int)rebind_800);
    if (!stale_upd_ok)
        goto fail_ctx;

    /* 3. Mode switch 800x600 -> 640x480 -> 800x600 testing aglSetDrawable stale invalidation directly. */
    if (!wait_screen_width(win, "\pGLMode Await 640x480 SetDraw", 640, 60 * 35)) {
        tb_log_line(&journal, "switch-640x480-setdraw=timeout");
        goto fail_ctx;
    }
    const Boolean direct_rebind_640 = api.aglSetDrawable(ctx, (CGrafPtr)win) != 0;
    if (!wait_screen_width(win, "\pGLMode Await 800x600 Restore", 800, 60 * 35)) {
        tb_log_line(&journal, "switch-800x600-restore=timeout");
        goto fail_ctx;
    }
    const Boolean direct_rebind_800 = api.aglSetDrawable(ctx, (CGrafPtr)win) != 0;
    tb_log_line(&journal, "stale-setdrawable-rebind=%s r640=%d r800=%d",
                (direct_rebind_640 && direct_rebind_800) ? "pass" : "fail",
                (int)direct_rebind_640, (int)direct_rebind_800);
    if (!direct_rebind_640 || !direct_rebind_800)
        goto fail_ctx;

    /* 4. Non-32-bit depth refusal (16-bit depth via SetDepth) and 32-bit recovery. */
    SetWTitle(win, "\pGLMode Depth16");
    has16 = HasDepth(GetMainDevice(), 16, 1, 1);
    has32 = HasDepth(GetMainDevice(), 32, 1, 1);
    OSErr sd16 = has16 ? SetDepth(GetMainDevice(), 16, 1, 1) : paramErr;
    pump_events(10);
    api.aglSwapBuffers(ctx);
    GLenum d16_swap_err = api.aglGetError();
    GLboolean d16_set_rc = api.aglSetDrawable(ctx, (CGrafPtr)win);
    GLenum d16_set_err = api.aglGetError();
    OSErr sd32 = has32 ? SetDepth(GetMainDevice(), 32, 1, 1) : paramErr;
    pump_events(15);
    GLboolean d32_rebind = api.aglSetDrawable(ctx, (CGrafPtr)win);
    api.glClearColor(1.0f, 1.0f, 0.0f, 1.0f);
    api.glClear(GL_COLOR_BUFFER_BIT);
    api.aglSwapBuffers(ctx);
    GLenum d32_err = api.aglGetError();
    uint32_t bar0_yellow = read_bar0_pixel(60 + 32, 60 + 32);
    const Boolean depth_ok = (has16 != 0 && sd16 == noErr &&
                              d16_swap_err == kAglBadDrawable &&
                              d16_set_rc == 0 && d16_set_err == kAglBadDrawable &&
                              sd32 == noErr && d32_rebind != 0 &&
                              d32_err == 0 && bar0_yellow == 0x00ffff00u);
    tb_log_line(&journal,
                "depth16-refusal=%s sd16=%d swap-err=%u set-rc=%d set-err=%u sd32=%d bar0=%06lx",
                depth_ok ? "pass" : "fail", (int)sd16, (unsigned)d16_swap_err,
                (int)d16_set_rc, (unsigned)d16_set_err, (int)sd32, (unsigned long)bar0_yellow);
    if (!depth_ok)
        goto fail_ctx;

    /* 5. Teardown AGL + CloseConnection, then verify QuickDraw PaintRect + CopyBits repaint. */
    SetWTitle(win, "\pGLMode QD Repaint");
    (void)api.aglSetCurrentContext(NULL);
    (void)api.aglSetDrawable(ctx, NULL);
    (void)api.aglDestroyContext(ctx);
    ctx = NULL;
    if (fmt) {
        api.aglDestroyPixelFormat(fmt);
        fmt = NULL;
    }
    agl_unload_api(&api);

    SetPort(win);
    ClipRect(&local_all);
    const Rect top_half = {0, 0, 64, 128};
    const Rect bot_half = {64, 0, 128, 128};
    RGBColor magenta = {0xffff, 0, 0xffff};
    RGBForeColor(&magenta);
    PaintRect(&top_half);
    ForeColor(blackColor);

    GWorldPtr gw = NULL;
    const Rect gw_rect = {0, 0, 64, 128};
    Boolean copybits_ran = false;
    if (NewGWorld(&gw, 32, &gw_rect, NULL, NULL, 0) == noErr && gw != NULL) {
        PixMapHandle gpm = GetGWorldPixMap(gw);
        if (LockPixels(gpm)) {
            CGrafPtr saved_port = NULL;
            GDHandle saved_gd = NULL;
            GetGWorld(&saved_port, &saved_gd);
            SetGWorld(gw, NULL);
            RGBColor cyan = {0, 0xffff, 0xffff};
            RGBForeColor(&cyan);
            PaintRect(&gw_rect);
            ForeColor(blackColor);
            SetGWorld(saved_port, saved_gd);
            SetPort(win);
            ForeColor(blackColor);
            BackColor(whiteColor);
            CopyBits((BitMap *)*gpm, &win->portBits, &gw_rect, &bot_half, srcCopy, NULL);
            UnlockPixels(gpm);
            copybits_ran = true;
        }
        DisposeGWorld(gw);
    }
    RGBColor qd_top = {0, 0, 0}, qd_bot = {0, 0, 0};
    SetPort(win);
    GetCPixel(32, 20, &qd_top);
    GetCPixel(32, 96, &qd_bot);
    uint32_t bar0_top = read_bar0_pixel(60 + 32, 60 + 20);
    uint32_t bar0_bot = read_bar0_pixel(60 + 32, 60 + 96);
    const Boolean qd_ok = copybits_ran &&
                          qd_top.red == 0xffff && qd_top.green == 0 && qd_top.blue == 0xffff &&
                          qd_bot.red == 0 && qd_bot.green == 0xffff && qd_bot.blue == 0xffff &&
                          bar0_top == 0x00ff00ffu && bar0_bot == 0x0000ffffu;
    tb_log_line(&journal, "post-teardown-qd=%s bar0-top=%06lx bar0-bot=%06lx",
                qd_ok ? "pass" : "fail", (unsigned long)bar0_top, (unsigned long)bar0_bot);
    DisposeWindow(win);
    tb_log_line(&journal, "mode-lifecycle=%s", qd_ok ? "pass" : "fail");
    tb_log_line(&journal, "app-exit");
    tb_log_close(&journal);
    return qd_ok ? 0 : 1;

fail_ctx:
    if (has32)
        (void)SetDepth(GetMainDevice(), 32, 1, 1);
    if (ctx) {
        (void)api.aglSetCurrentContext(NULL);
        (void)api.aglDestroyContext(ctx);
    }
    if (fmt)
        api.aglDestroyPixelFormat(fmt);
    agl_unload_api(&api);
    if (win)
        DisposeWindow(win);
fail_early:
    tb_log_line(&journal, "mode-lifecycle=fail");
    tb_log_line(&journal, "app-exit");
    tb_log_close(&journal);
    return 1;
}
"""

HELPER_CMAKE = """
cmake_minimum_required(VERSION 3.16)
project(W2HostedOpenGLHelpers C)

function(add_w2_app target src)
    add_application(${target} ${src} /testbench/testbench_common.r TYPE APPL CREATOR NSTB)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    target_include_directories(${target} PRIVATE /testbench /launcher)
endfunction()

add_w2_app(OpenGLStockProbe stock_probe.c)
target_link_libraries(OpenGLStockProbe NameRegistryLib)

add_w2_app(OpenGLLifecyclePrep lifecycle_prep.c)

add_w2_app(OpenGLModeProbe mode_probe.c)
target_link_libraries(OpenGLModeProbe NameRegistryLib)
"""


def build_helper_probes(helper_dir: Path) -> dict[str, str]:
    src_dir = helper_dir / "src"
    out_dir = helper_dir / "bin"
    needed = ("OpenGLStockProbe.bin", "OpenGLLifecyclePrep.bin", "OpenGLModeProbe.bin")
    if all((out_dir / n).is_file() for n in needed):
        return {n: file_sha256(out_dir / n) for n in needed}
    src_dir.mkdir(parents=True, exist_ok=True)
    out_dir.mkdir(parents=True, exist_ok=True)
    (src_dir / "stock_probe.c").write_text(STOCK_PROBE_C.lstrip(), encoding="utf-8")
    (src_dir / "lifecycle_prep.c").write_text(LIFECYCLE_PREP_C.lstrip(), encoding="utf-8")
    (src_dir / "mode_probe.c").write_text(MODE_PROBE_C.lstrip(), encoding="utf-8")
    (src_dir / "CMakeLists.txt").write_text(HELPER_CMAKE.lstrip(), encoding="utf-8")
    subprocess.run(
        [
            "docker",
            "run",
            "--rm",
            "--platform",
            "linux/amd64",
            "-v",
            f"{src_dir.resolve()}:/src:ro",
            "-v",
            f"{(TOOLS_DIR / 'guest-testbench').resolve()}:/testbench:ro",
            "-v",
            f"{(TOOLS_DIR / 'guest-tools-launcher').resolve()}:/launcher:ro",
            "-v",
            f"{out_dir.resolve()}:/out",
            RETRO68_IMAGE,
            "sh",
            "-lc",
            "set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release "
            "-DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake "
            "&& cmake --build /out",
        ],
        check=True,
    )
    return {n: file_sha256(out_dir / n) for n in needed}


def build_testout_with_text(
    work: Path, app_bin: Path, app_name: str, extra_files: dict[str, str] | None = None
) -> Path:
    exchange = build_testout_disk(work, app_bin, app_name=app_name)
    if not extra_files:
        return exchange
    state = work / ".hcwd-extra"
    env = {**os.environ, "HFSUTILS_STATE": str(state)}
    subprocess.run(["hmount", str(exchange)], env=env, check=True, capture_output=True, text=True)
    try:
        for name, content in extra_files.items():
            host_txt = work / f".extra-{name}"
            host_txt.write_text(content, encoding="utf-8")
            subprocess.run(
                ["hcopy", "-t", str(host_txt), f":{name}"],
                env=env,
                check=True,
                capture_output=True,
                text=True,
            )
            subprocess.run(
                ["hattrib", "-t", "TEXT", "-c", "ttxt", f":{name}"],
                env=env,
                check=True,
                capture_output=True,
                text=True,
            )
            host_txt.unlink(missing_ok=True)
    finally:
        subprocess.run(["humount"], env=env, capture_output=True, text=True)
        state.unlink(missing_ok=True)
    return exchange


def verify_boot_health(
    run_dir: Path,
    outcome: dict[str, Any],
    *,
    expect_sheepstation: bool = True,
    guest_vm: str = "on",
    snapshot: Any = None,
) -> dict[str, Any]:
    log = (run_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    dserr = failure_bundle.analyze_dserr(log, snapshot=snapshot)
    if (
        not observe.saw_clean_shutdown(log)
        or not outcome.get("powerdown")
        or outcome.get("exit_code") != 0
        or observe.saw_guest_crash(log)
        or dserr.status != "clean"
    ):
        raise RuntimeError(
            f"guest health/shutdown failed in {run_dir}: outcome={outcome} dserr={dserr.to_dict()}"
        )
    scanout = STANDARD_SCANOUT.search(log)
    if not scanout:
        raise RuntimeError(f"native display scanout missing in {run_dir}")
    of_match = SHEEPSTATION_OF_WITNESS.search(log)
    if expect_sheepstation and not of_match:
        raise RuntimeError(f"SheepStation Display OF identity missing in {run_dir}")
    if not expect_sheepstation and of_match:
        raise RuntimeError(f"unexpected SheepStation Display OF identity in {run_dir}")
    vm = vm_policy.read(log)
    if guest_vm == "on" and not vm.vm_started:
        raise RuntimeError(f"expected VM on in {run_dir}, got {vm.to_dict()}")
    if guest_vm == "off" and (vm.vm_started or vm.state != vm_policy.HYBRID):
        raise RuntimeError(f"expected hybrid VM off in {run_dir}, got {vm.to_dict()}")
    if guest_vm == "disk" and vm.vm_started:
        raise RuntimeError(f"expected saved disk VM off in {run_dir}, got {vm.to_dict()}")
    unhandled = [
        {"selector": int(sel), "name": name} for sel, name in UNHANDLED_RE.findall(log)
    ]
    return {
        "display_scanout_witness": scanout[0],
        "of_identity_witness": of_match[0] if of_match else None,
        "guest_vm": guest_vm,
        "guest_vm_witness": vm.to_dict(),
        "dserr": dserr.to_dict(),
        "shutdown": outcome,
        "unhandled_gl_selectors": unhandled,
        **fast_path.receipts(log, runner="sheepstation-hosted-opengl"),
    }


def run_testout_app_boot(
    *,
    source_disk: Path,
    dest_disk: Path,
    run_dir: Path,
    app_bin: Path,
    app_name: str,
    journal_name: str | None,
    guest_vm: str = "on",
    sheepstation_display: bool = True,
    opengl_spike: bool = False,
    extra_testout_files: dict[str, str] | None = None,
    screen: str = "win/800/600",
    wait_modal: bool = False,
    timeout_s: int = 300,
) -> dict[str, Any]:
    run_dir.mkdir(parents=True, exist_ok=True)
    exchange = build_testout_with_text(run_dir, app_bin, app_name, extra_testout_files)
    base_env = (
        SHEEPSTATION_DISPLAY_ENV
        if sheepstation_display
        else {k: "0" for k in SHEEPSTATION_DISPLAY_ENV if k != "NS_SHEEPSTATION_DISPLAY"}
    )
    env = {
        **base_env,
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_OPENGL_SPIKE": "1" if opengl_spike else "0",
        "NS_OPENGL_SPIKE_TIMINGS": "1" if opengl_spike else "0",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if guest_vm == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }
    start_floor = int(time.time()) - 2
    staging_disk = dest_disk.with_suffix(".staging.dsk")
    staging_disk.unlink(missing_ok=True)
    exact_lease: dict[str, Any] | None = None
    outcome: dict[str, Any] | None = None
    try:
        with GuestSession(
            source_disk,
            run_dir / "ui",
            profile=STANDARD_DISPLAY_PROFILE,
            clone_dest=staging_disk,
            extra_env=env,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            console_transport=None,
            timeout=timeout_s,
            emulator_args=("--ether", "slirp", "--screen", screen),
        ) as guest:
            try:
                exact_lease = verify_live_exact_lease(
                    Path(guest.lease_identity.rundir_text), start_floor
                )
                bin_path = Path(guest.lease_identity.binary)
                bin_sha = file_sha256(bin_path)
                if not wait_for_desktop(guest.guard, 130):
                    raise RuntimeError(f"Finder desktop not reached in {run_dir}")
                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                finder.open_path(
                    driver,
                    ("TestOut",),
                    focus_desktop=True,
                    timeout=35,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text(app_name, delay=0.06)
                time.sleep(0.7)
                driver.key("super-o")
                if wait_modal:
                    modal_snap = driver.wait_for(
                        lambda s: s.modal_active or s.front_window_is_dialog_record,
                        timeout=25,
                        step=f"{app_name} completion modal",
                    )
                    (run_dir / "modal.json").write_text(
                        json.dumps(modal_snap.raw, indent=2) + "\n", encoding="utf-8"
                    )
                    console.capture_region(str(run_dir / "modal.png"), 100, 110, 540, 320)
                    driver.key("return")
                time.sleep(3.0)
                snap = driver.wait_for(
                    finder.is_finder_owner, timeout=35, step=f"{app_name} returned to Finder"
                )
                outcome = guest.shutdown(timeout=70)
            finally:
                guest.runner.copy_artifacts(run_dir)
                _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

        health = verify_boot_health(
            run_dir,
            outcome,
            expect_sheepstation=sheepstation_display,
            guest_vm=guest_vm,
            snapshot=snap,
        )
        journal_text = (
            read_testout_journal(exchange, run_dir, journal_name=journal_name)
            if journal_name
            else None
        )
        os.replace(staging_disk, dest_disk)
    except BaseException:
        staging_disk.unlink(missing_ok=True)
        exchange.unlink(missing_ok=True)
        raise
    exchange.unlink(missing_ok=True)
    result = {
        "verdict": "PASS",
        "app": app_name,
        "binary_sha256": bin_sha,
        "binary_build_id": binary_build_id(bin_path, run_dir / "launch"),
        "exact_lease_identity": exact_lease,
        "journal": journal_text,
        **health,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def run_disc_opengl_setup_boot(
    *,
    source_disk: Path,
    dest_disk: Path,
    run_dir: Path,
    disc_image: Path,
    disc_volume_name: str,
    action: str,
    opengl_spike: bool,
    expect_refusal: bool = False,
) -> dict[str, Any]:
    app_name, expected_phrase = {
        "install": ("Install Hosted OpenGL", "Hosted OpenGL has been prepared."),
        "restore": ("Restore Apple OpenGL", "Apple OpenGL is active on disk."),
    }[action]
    run_dir.mkdir(parents=True, exist_ok=True)
    env = {
        **SHEEPSTATION_DISPLAY_ENV,
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_OPENGL_SPIKE": "1" if opengl_spike else "0",
        "NS_M18_ATAPI_DEVICE": "1",
    }
    start_floor = int(time.time()) - 2
    staging_disk = dest_disk.with_suffix(".staging.dsk")
    staging_disk.unlink(missing_ok=True)
    exact_lease: dict[str, Any] | None = None
    outcome: dict[str, Any] | None = None
    try:
        with GuestSession(
            source_disk,
            run_dir / "ui",
            profile=STANDARD_DISPLAY_PROFILE,
            clone_dest=staging_disk,
            extra_env=env,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            console_transport=None,
            timeout=280,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                exact_lease = verify_live_exact_lease(
                    Path(guest.lease_identity.rundir_text), start_floor
                )
                bin_path = Path(guest.lease_identity.binary)
                bin_sha = file_sha256(bin_path)
                if not wait_for_desktop(guest.guard, 120):
                    raise RuntimeError(f"Finder desktop not reached in {run_dir}")
                time.sleep(2.0)
                inserted = volumes.optical_insert(guest.attach_rpc(), str(disc_image))
                if not (inserted.get("ok") and inserted.get("present")):
                    raise RuntimeError(f"optical_insert failed in {run_dir}: {inserted}")
                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                finder.open_path(
                    driver,
                    (disc_volume_name, "Hosted OpenGL"),
                    focus_desktop=True,
                    timeout=35,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text(app_name, delay=0.06)
                time.sleep(0.7)
                driver.key("super-o")
                modal_snap = driver.wait_for(
                    lambda s: s.modal_active or s.front_window_is_dialog_record,
                    timeout=25,
                    step=f"{app_name} completion dialog",
                )
                (run_dir / "completion.json").write_text(
                    json.dumps(modal_snap.raw, indent=2) + "\n", encoding="utf-8"
                )
                console.capture_region(str(run_dir / "completion.png"), 110, 120, 560, 320)
                detail = json.dumps(modal_snap.raw)
                if expect_refusal:
                    if "Hosted OpenGL setup stopped." not in detail:
                        raise RuntimeError(
                            f"expected damaged-backup refusal dialog, got: {detail}"
                        )
                else:
                    if (
                        "Hosted OpenGL setup stopped." in detail
                        or "Could not open the setup log." in detail
                    ):
                        raise RuntimeError(f"{app_name} failed dialog: {detail}")
                driver.key("return")
                snap = driver.wait_for(
                    finder.is_finder_owner, timeout=25, step=f"{app_name} returned to Finder"
                )
                outcome = guest.shutdown(timeout=70)
            finally:
                guest.runner.copy_artifacts(run_dir)
                _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

        health = verify_boot_health(
            run_dir, outcome, expect_sheepstation=True, guest_vm="on", snapshot=snap
        )
        hfs_state = inspect_hfs_opengl_state(staging_disk)
        os.replace(staging_disk, dest_disk)
    except BaseException:
        staging_disk.unlink(missing_ok=True)
        raise
    result = {
        "verdict": "PASS",
        "disc": str(disc_image),
        "disc_volume": disc_volume_name,
        "action": action,
        "expected_phrase": expected_phrase,
        "expect_refusal": expect_refusal,
        "dialog_matched_phrase": expected_phrase in detail,
        "binary_sha256": bin_sha,
        "binary_build_id": binary_build_id(bin_path, run_dir / "launch"),
        "exact_lease_identity": exact_lease,
        "hfs_state": hfs_state,
        **health,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def run_routine_guest_tools_update_boot(
    *,
    source_disk: Path,
    dest_disk: Path,
    run_dir: Path,
    disc_image: Path,
) -> dict[str, Any]:
    """Boot a disk carrying a v12 Guest Tools receipt, run Setup Guest Tools v13 routine
    update without checking Hosted OpenGL Preview, and verify OpenGLLibrary is untouched."""
    run_dir.mkdir(parents=True, exist_ok=True)
    env = {
        **SHEEPSTATION_DISPLAY_ENV,
        "NS_UI_AUTH": "1",
        "NS_RTC_EPOCH": "3879871200",
        "NS_M18_GUEST_VM_OFF": "0",
        "NS_OPENGL_SPIKE": "0",
        "NS_M18_ATAPI_DEVICE": "1",
    }
    start_floor = int(time.time()) - 2
    staging_disk = dest_disk.with_suffix(".staging.dsk")
    staging_disk.unlink(missing_ok=True)
    exact_lease: dict[str, Any] | None = None
    outcome: dict[str, Any] | None = None
    try:
        with GuestSession(
            source_disk,
            run_dir / "ui",
            profile=STANDARD_DISPLAY_PROFILE,
            clone_dest=staging_disk,
            extra_env=env,
            native=native_nvram.launch_inputs("off"),
            admission_mode="shared",
            foreground_qualified=True,
            console_transport=None,
            timeout=300,
            emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
        ) as guest:
            try:
                exact_lease = verify_live_exact_lease(
                    Path(guest.lease_identity.rundir_text), start_floor
                )
                bin_path = Path(guest.lease_identity.binary)
                bin_sha = file_sha256(bin_path)
                if not wait_for_desktop(guest.guard, 120):
                    raise RuntimeError(f"Finder desktop not reached in {run_dir}")
                time.sleep(2.0)
                inserted = volumes.optical_insert(guest.attach_rpc(), str(disc_image))
                if not (inserted.get("ok") and inserted.get("present")):
                    raise RuntimeError(f"optical_insert failed in {run_dir}: {inserted}")
                console = guest.attach_console()
                driver = UiDriver(
                    session=guest,
                    console=console,
                    snapshot_transport=guest.snapshot_transport,
                    dump_dir=guest.dump_dir,
                    artifacts_dir=run_dir,
                    guard_pipeline=guards.GuardPipeline(
                        [guards.DSErrGuard(), guards.DiskRepairGuard()]
                    ),
                )
                finder.open_path(
                    driver,
                    ("SheepStation Guest Tools",),
                    focus_desktop=True,
                    timeout=35,
                    settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
                )
                driver.key("esc")
                driver.type_text("Setup Guest Tools", delay=0.06)
                time.sleep(0.7)
                driver.key("super-o")

                # 1. Dismiss advisory alerts ("Guest Tools update available (v12 -> v13)."
                # and optional display/ATI notes) until modeless "Setup Guest Tools" window opens.
                saw_v12_v13_alert = False
                alert_idx = 0
                deadline = time.monotonic() + 40
                choose_snap = None
                while time.monotonic() < deadline:
                    snap_now = driver.snapshot(timeout=4)
                    win_now = snap_now.front_window()
                    if (
                        snap_now.raw.get("frontApp") == "Setup Guest Tools"
                        and not snap_now.modal_active
                        and win_now is not None
                        and win_now.title == "Setup Guest Tools"
                    ):
                        choose_snap = snap_now
                        break
                    if snap_now.modal_active or snap_now.front_window_is_dialog_record:
                        alert_idx += 1
                        raw_txt = json.dumps(snap_now.raw)
                        (run_dir / f"wizard-alert-{alert_idx}.json").write_text(
                            json.dumps(snap_now.raw, indent=2) + "\n", encoding="utf-8"
                        )
                        console.capture_region(
                            str(run_dir / f"wizard-alert-{alert_idx}.png"), 120, 120, 560, 280
                        )
                        if "v12 -> v13" in raw_txt:
                            saw_v12_v13_alert = True
                        driver.key("return")
                        time.sleep(0.9)
                        continue
                    time.sleep(0.5)

                if choose_snap is None:
                    raise RuntimeError("Setup Guest Tools window did not reach selection page")
                (run_dir / "wizard-choose-defaults.json").write_text(
                    json.dumps(choose_snap.raw, indent=2) + "\n", encoding="utf-8"
                )
                console.capture(str(run_dir / "wizard-choose-defaults.png"))

                # Verify from UI control items that checkbox #14 (Hosted OpenGL Preview,
                # wizard_order 75, the 15th checkbox) has value == 0 by default!
                fidx = int(choose_snap.raw.get("frontWindowIndex", 0) or 0)
                raw_win = choose_snap.raw["windows"][fidx]
                control_rows = []
                clear_btn_pt = None
                for raw_item in raw_win.get("items", ()):
                    itype = raw_item.get("type", "")
                    rect = raw_item.get("rect") or (raw_item.get("live") or {}).get("rect")
                    if itype == "control" and isinstance(rect, dict):
                        val = int((raw_item.get("live") or {}).get("value", raw_item.get("value", 0)))
                        cx = (int(rect["left"]) + int(rect["right"])) // 2
                        cy = (int(rect["top"]) + int(rect["bottom"])) // 2
                        control_rows.append((int(rect["top"]), val, (cx, cy)))
                    elif itype == "button" and raw_item.get("text") == "Clear All" and isinstance(rect, dict):
                        cx = (int(rect["left"]) + int(rect["right"])) // 2
                        cy = (int(rect["top"]) + int(rect["bottom"])) // 2
                        clear_btn_pt = (cx, cy)

                control_rows.sort(key=lambda r: r[0])
                checkboxes = [r[1] for r in control_rows]
                if len(checkboxes) != 15:
                    raise RuntimeError(
                        f"expected 15 wizard checkboxes in Setup Guest Tools, got {len(checkboxes)}: {checkboxes}"
                    )
                if checkboxes[14] != 0:
                    raise RuntimeError(
                        f"Hosted OpenGL Preview (row 14) must be unchecked (0) by default, got {checkboxes}"
                    )

                # Click "Clear All", then click row 1 ("Set Time Zone") checkbox directly to select ONLY it.
                if clear_btn_pt is None:
                    raise RuntimeError("Clear All button not found in Setup Guest Tools")
                tz_checkbox_pt = control_rows[1][2]
                uidump.sync_guest_geometry(console, choose_snap)
                driver.click_when_converged(*clear_btn_pt, settle=1.5)
                time.sleep(0.6)
                driver.click_when_converged(*tz_checkbox_pt, settle=1.5)
                time.sleep(0.6)
                console.capture(str(run_dir / "wizard-choose-routine.png"))

                # Advance to Review..., capture, then Run Tools!
                driver.key("return")
                time.sleep(0.9)
                console.capture(str(run_dir / "wizard-review.png"))
                driver.key("return")
                time.sleep(1.2)

                # Dismiss any modal alerts emitted by the selected tool until Setup Guest Tools
                # returns to its modeless results window (whose default button is "Done").
                tool_alert_idx = 0
                res_deadline = time.monotonic() + 35
                res_snap = None
                while time.monotonic() < res_deadline:
                    snap_now = driver.snapshot(timeout=4)
                    if snap_now.modal_active or snap_now.front_window_is_dialog_record:
                        tool_alert_idx += 1
                        (run_dir / f"tool-alert-{tool_alert_idx}.json").write_text(
                            json.dumps(snap_now.raw, indent=2) + "\n", encoding="utf-8"
                        )
                        driver.key("return")
                        time.sleep(1.0)
                        continue
                    if snap_now.raw.get("frontApp") == "Setup Guest Tools":
                        fidx_now = int(snap_now.raw.get("frontWindowIndex", 0) or 0)
                        wins_now = snap_now.raw.get("windows") or ()
                        items_now = wins_now[fidx_now].get("items", ()) if fidx_now < len(wins_now) else ()
                        if any(it.get("text") == "Done" for it in items_now):
                            res_snap = snap_now
                            break
                    time.sleep(0.5)

                if res_snap is None:
                    raise RuntimeError("Setup Guest Tools did not reach Done results page")
                (run_dir / "wizard-results.json").write_text(
                    json.dumps(res_snap.raw, indent=2) + "\n", encoding="utf-8"
                )
                console.capture(str(run_dir / "wizard-results.png"))
                driver.key("return")
                snap = driver.wait_for(
                    finder.is_finder_owner,
                    timeout=25,
                    step="Setup Guest Tools exited to Finder",
                )
                outcome = guest.shutdown(timeout=70)
            finally:
                guest.runner.copy_artifacts(run_dir)
                _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

        health = verify_boot_health(
            run_dir, outcome, expect_sheepstation=True, guest_vm="on", snapshot=snap
        )
        hfs_state = inspect_hfs_opengl_state(staging_disk)
        os.replace(staging_disk, dest_disk)
    except BaseException:
        staging_disk.unlink(missing_ok=True)
        raise
    receipt_txt = hfs_state["texts"].get("Preferences/SheepStation Tools Receipt", "")
    if "DISC_VERSION=13" not in receipt_txt:
        raise RuntimeError(
            f"routine Guest Tools update did not publish DISC_VERSION=13 receipt: {receipt_txt!r}"
        )
    if not saw_v12_v13_alert:
        raise RuntimeError(
            "routine Guest Tools update did not observe the v12 -> v13 upgrade alert"
        )
    if tuple(hfs_state["libraries"].get("Extensions/OpenGLLibrary", ())) != APPLE_OPENGL_FORKS:
        raise RuntimeError(
            f"routine Guest Tools update modified OpenGLLibrary! {hfs_state['libraries']}"
        )
    if hfs_state["backup_dir_exists"] or "OpenGL Spike Backup/OpenGLLibrary" in hfs_state["libraries"]:
        raise RuntimeError(
            f"routine Guest Tools update unexpectedly created OpenGL Spike Backup: {hfs_state}"
        )
    result = {
        "verdict": "PASS",
        "saw_v12_v13_update_alert": saw_v12_v13_alert,
        "default_checkbox_values": checkboxes,
        "hosted_opengl_checkbox_default": checkboxes[14],
        "binary_sha256": bin_sha,
        "binary_build_id": binary_build_id(bin_path, run_dir / "launch"),
        "exact_lease_identity": exact_lease,
        "hfs_state": hfs_state,
        **health,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def run_mode_probe_arm(
    *,
    source_disk: Path,
    run_dir: Path,
    mode_probe_bin: Path,
    guest_vm: str,
    arm_label: str,
) -> dict[str, Any]:
    run_dir.mkdir(parents=True, exist_ok=True)
    clone_disk = run_dir / "system.dsk"
    exchange = build_testout_disk(run_dir, mode_probe_bin, app_name="OpenGLModeProbe")
    env = {
        **SHEEPSTATION_DISPLAY_ENV,
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_OPENGL_SPIKE": "1",
        "NS_OPENGL_SPIKE_TIMINGS": "1",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if guest_vm == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(exchange),
    }
    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    outcome: dict[str, Any] | None = None
    with GuestSession(
        source_disk,
        run_dir / "ui",
        profile=STANDARD_DISPLAY_PROFILE,
        clone_dest=clone_disk,
        extra_env=env,
        native=native_nvram.launch_inputs("off"),
        admission_mode="shared",
        foreground_qualified=True,
        console_transport=None,
        timeout=340,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        try:
            exact_lease = verify_live_exact_lease(
                Path(guest.lease_identity.rundir_text), start_floor
            )
            bin_path = Path(guest.lease_identity.binary)
            bin_sha = file_sha256(bin_path)
            if not wait_for_desktop(guest.guard, 130):
                raise RuntimeError(f"Finder desktop not reached in {run_dir}")
            rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
            if rpc_endpoint is None:
                raise RuntimeError(f"C2.0 RPC endpoint missing from boot.log in {run_dir}")
            ensure_guest_mode(rpc_endpoint, 800, 600)
            console = guest.attach_console()
            driver = UiDriver(
                session=guest,
                console=console,
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=run_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            finder.open_path(
                driver,
                ("TestOut",),
                focus_desktop=True,
                timeout=35,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
            driver.key("esc")
            driver.type_text("OpenGLModeProbe", delay=0.06)
            time.sleep(0.7)
            log_offset = len(guest.log_text())
            driver.key("super-o")

            # Drive the 4 live resolution handshakes requested by OpenGLModeProbe.
            handshakes = [
                ("GLMode Await 640x480", 640, 480),
                ("GLMode Await 800x600", 800, 600),
                ("GLMode Await 640x480 SetDraw", 640, 480),
                ("GLMode Await 800x600 Restore", 800, 600),
            ]
            for want_title, tw, th in handshakes:
                driver.wait_for(
                    lambda s, wt=want_title: (
                        s.front_window() is not None and s.front_window().title == wt
                    ),
                    timeout=35,
                    step=f"await {want_title}",
                )
                ensure_guest_mode(rpc_endpoint, tw, th)

            snap = driver.wait_for(
                finder.is_finder_owner,
                timeout=45,
                step="OpenGLModeProbe exited to Finder",
            )
            console.capture(str(run_dir / "post-teardown-finder.png"))
            outcome = guest.shutdown(timeout=70)
        finally:
            guest.runner.copy_artifacts(run_dir)
            _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

    health = verify_boot_health(
        run_dir, outcome, expect_sheepstation=True, guest_vm=guest_vm, snapshot=snap
    )
    journal = read_testout_journal(exchange, run_dir, journal_name="opengl_mode_probe.txt")
    exchange.unlink(missing_ok=True)
    clone_disk.unlink(missing_ok=True)

    required_tokens = (
        "of-identity=pass",
        "initial-800x600-swap=pass",
        "stale-swap-invalidation=pass",
        "stale-update-invalidation=pass",
        "stale-setdrawable-rebind=pass",
        "depth16-refusal=pass",
        "post-teardown-qd=pass",
        "mode-lifecycle=pass",
    )
    for tok in required_tokens:
        if tok not in journal:
            raise RuntimeError(f"OpenGLModeProbe missing {tok} in {run_dir}:\n{journal}")

    sub_log = (run_dir / "boot.log").read_text(encoding="utf-8", errors="replace")[log_offset:]
    required_host_logs = (
        "[OPENGL-SPIKE] invalidated stale window drawable on aglSwapBuffers:",
        "[OPENGL-SPIKE] invalidated stale window drawable on aglUpdateContext:",
        "[OPENGL-SPIKE] invalidated stale window drawable on aglSetDrawable:",
        "[OPENGL-SPIKE] refused window drawable on aglSwapBuffers: non-32-bit depth=16",
        "[OPENGL-SPIKE] refused window drawable on aglSetDrawable: non-32-bit depth=16",
    )
    for needle in required_host_logs:
        if needle not in sub_log:
            raise RuntimeError(f"missing host diagnostic {needle!r} in {run_dir}/boot.log")

    summaries = HOST_SUMMARY.findall(sub_log)
    result = {
        "verdict": "PASS",
        "arm": arm_label,
        "binary_sha256": bin_sha,
        "binary_build_id": binary_build_id(bin_path, run_dir / "launch"),
        "exact_lease_identity": exact_lease,
        "host_opengl_summaries": summaries,
        "journal": journal,
        **health,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def run_gltron_arm(
    *,
    source_disk: Path,
    run_dir: Path,
    guest_vm: str,
    arm_label: str,
) -> dict[str, Any]:
    run_dir.mkdir(parents=True, exist_ok=True)
    sys_clone = run_dir / "system.dsk"
    gltron_disk = run_dir / "gltron.dmg"
    clone_disk(GLTRON_STOCK_DMG, gltron_disk)
    env = {
        **SHEEPSTATION_DISPLAY_ENV,
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_OPENGL_SPIKE": "1",
        "NS_OPENGL_SPIKE_TIMINGS": "1",
        "NS_OPENGL_SPIKE_STARTUP_TRACE": "1",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_DISK_CLASSIC": "1",
        "NS_M18_DISK_CLASSIC_DELAY": "2" if guest_vm == "on" else "12",
        "NS_M18_DISK_CLASSIC_IMAGE": str(gltron_disk),
    }
    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    outcome: dict[str, Any] | None = None
    with GuestSession(
        source_disk,
        run_dir / "ui",
        profile=STANDARD_DISPLAY_PROFILE,
        clone_dest=sys_clone,
        extra_env=env,
        native=native_nvram.launch_inputs("off"),
        admission_mode="shared",
        foreground_qualified=True,
        console_transport=None,
        timeout=300,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        try:
            exact_lease = verify_live_exact_lease(
                Path(guest.lease_identity.rundir_text), start_floor
            )
            bin_path = Path(guest.lease_identity.binary)
            bin_sha = file_sha256(bin_path)
            if not wait_for_desktop(guest.guard, 130):
                raise RuntimeError(f"Finder desktop not reached in {run_dir}")
            rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
            if rpc_endpoint is None:
                raise RuntimeError(f"C2.0 RPC endpoint missing from boot.log in {run_dir}")
            ensure_guest_mode(rpc_endpoint, 800, 600)
            console = guest.attach_console()
            driver = UiDriver(
                session=guest,
                console=console,
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=run_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            finder.open_path(
                driver,
                ("GLTronWork", "GLTron"),
                focus_desktop=True,
                timeout=35,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
            driver.key("esc")
            driver.type_text("GLTron", delay=0.07)
            time.sleep(0.7)
            log_offset = len(guest.log_text())
            driver.key("super-o")
            t0 = time.monotonic()

            def at(sec: float) -> None:
                time.sleep(max(0.0, t0 + sec - time.monotonic()))

            def tap_keys(sec: float, *keys_seq: str) -> None:
                at(sec)
                for k in keys_seq:
                    console.key_down(k)
                    time.sleep(0.13)
                    console.key_up(k)
                    time.sleep(0.85)

            def cap(name: str, sec: float) -> Path:
                at(sec)
                out_p = run_dir / f"{name}.png"
                console.capture_region(str(out_p), 40, 35, 715, 525)
                return out_p

            menu_png = cap("menu", 8.0)
            tap_keys(10.0, "space")
            cap("game-menu", 11.5)
            tap_keys(13.0, "space")
            cap("paused", 16.0)
            tap_keys(18.0, "space")
            race1_png = cap("race-1", 19.5)
            race2_png = cap("race-2", 21.5)
            tap_keys(23.0, "esc")
            cap("quit-menu", 24.5)
            tap_keys(25.5, "up", "space")
            cap("credits", 28.5)
            tap_keys(30.0, "space")
            snap = driver.wait_for(
                finder.is_finder_owner, timeout=25, step="GLTron returned to Finder"
            )
            outcome = guest.shutdown(timeout=70)
        finally:
            guest.runner.copy_artifacts(run_dir)
            _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

    health = verify_boot_health(
        run_dir, outcome, expect_sheepstation=True, guest_vm=guest_vm, snapshot=snap
    )
    sub_log = (run_dir / "boot.log").read_text(encoding="utf-8", errors="replace")[log_offset:]
    summaries = HOST_SUMMARY.findall(sub_log)
    if not summaries:
        raise RuntimeError(f"GLTron produced no HOST_SUMMARY receipt in {run_dir}")
    swaps, rejected, swap_us, readback_us, max_swap_us = map(int, summaries[-1])
    if swaps < 40 or rejected != 0:
        raise RuntimeError(
            f"GLTron swap summary failed in {run_dir}: swaps={swaps} rejected={rejected}"
        )
    menu_tiles = scene_content_tiles(menu_png)
    race1_tiles = scene_content_tiles(race1_png)
    race2_tiles = scene_content_tiles(race2_png)
    with Image.open(race1_png) as im1, Image.open(race2_png) as im2:
        motion = ImageChops.difference(im1.convert("RGB"), im2.convert("RGB")).getbbox() is not None
    if race1_tiles < 4 or race2_tiles < 4 or not motion:
        raise RuntimeError(
            f"GLTron scene validation failed in {run_dir}: tiles=({race1_tiles},{race2_tiles}) motion={motion}"
        )
    gltron_disk.unlink(missing_ok=True)
    sys_clone.unlink(missing_ok=True)
    result = {
        "verdict": "PASS",
        "title": "GLTron 0.70",
        "arm": arm_label,
        "binary_sha256": bin_sha,
        "binary_build_id": binary_build_id(bin_path, run_dir / "launch"),
        "exact_lease_identity": exact_lease,
        "host_opengl": {
            "swaps": swaps,
            "rejected": rejected,
            "swap_us": swap_us,
            "readback_us": readback_us,
            "max_swap_us": max_swap_us,
        },
        "scene": {
            "menu_tiles": menu_tiles,
            "race1_tiles": race1_tiles,
            "race2_tiles": race2_tiles,
            "frame_motion_observed": motion,
        },
        **health,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def run_cinebench_arm(
    *,
    source_disk: Path,
    run_dir: Path,
    guest_vm: str,
    arm_label: str,
) -> dict[str, Any]:
    run_dir.mkdir(parents=True, exist_ok=True)
    sys_clone = run_dir / "system.dsk"
    env = {
        **SHEEPSTATION_DISPLAY_ENV,
        "NS_DYNAMIC_RESIZE": "1",
        "NS_UI_AUTH": "1",
        "NS_OPENGL_SPIKE": "1",
        "NS_OPENGL_SPIKE_TIMINGS": "1",
        "NS_OPENGL_SPIKE_STARTUP_TRACE": "1",
        "NS_M18_GUEST_VM_OFF": "1" if guest_vm == "off" else "0",
        "NS_M18_ATAPI_DEVICE": "1",
        "NS_M18_ATAPI_IMAGE": str(CLASSIC_BENCH_CDR),
    }
    start_floor = int(time.time()) - 2
    exact_lease: dict[str, Any] | None = None
    outcome: dict[str, Any] | None = None
    with GuestSession(
        source_disk,
        run_dir / "ui",
        profile=STANDARD_DISPLAY_PROFILE,
        clone_dest=sys_clone,
        extra_env=env,
        native=native_nvram.launch_inputs("off"),
        admission_mode="shared",
        foreground_qualified=True,
        console_transport=None,
        timeout=320,
        emulator_args=("--ether", "slirp", "--screen", "win/800/600"),
    ) as guest:
        try:
            exact_lease = verify_live_exact_lease(
                Path(guest.lease_identity.rundir_text), start_floor
            )
            bin_path = Path(guest.lease_identity.binary)
            bin_sha = file_sha256(bin_path)
            if not wait_for_desktop(guest.guard, 130):
                raise RuntimeError(f"Finder desktop not reached in {run_dir}")
            rpc_endpoint = rpc.socket_path_from_log(guest.log_text())
            if rpc_endpoint is None:
                raise RuntimeError(f"C2.0 RPC endpoint missing from boot.log in {run_dir}")
            ensure_guest_mode(rpc_endpoint, 800, 600)
            console = guest.attach_console()
            driver = UiDriver(
                session=guest,
                console=console,
                snapshot_transport=guest.snapshot_transport,
                dump_dir=guest.dump_dir,
                artifacts_dir=run_dir,
                guard_pipeline=guards.GuardPipeline(
                    [guards.DSErrGuard(), guards.DiskRepairGuard()]
                ),
            )
            finder.open_path(
                driver,
                ("ClassicBench", "CINEBENCH 2003"),
                focus_desktop=True,
                timeout=35,
                settle_restore=waits.DEFAULT_RESTORE_SETTLE_S,
            )
            driver.key("esc")
            driver.type_text("CINEBENCH 2003", delay=0.07)
            time.sleep(0.7)
            log_offset = len(guest.log_text())
            driver.key("super-o")

            cb_snap = driver.wait_for(
                lambda s: s.raw.get("frontApp") == "CINEBENCH 2003"
                and s.front_window() is not None,
                timeout=30,
                step="CINEBENCH 2003 window ready",
            )
            time.sleep(2.0)
            uidump.sync_guest_geometry(console, cb_snap)
            console.capture(str(run_dir / "before-start.png"))
            # OpenGL HW-L Start button at (58, 490) in the 800x600 window.
            driver.click_when_converged(58, 490, settle=1.5)

            max_tiles = 0
            best_frame = None
            prev_sw = -1
            t0 = time.monotonic()
            for elapsed in (4, 9, 14, 20, 27, 35, 44, 54):
                time.sleep(max(0.0, t0 + elapsed - time.monotonic()))
                vp = run_dir / f"viewport-{elapsed}.png"
                console.capture_region(str(vp), 190, 43, 590, 490)
                tiles = scene_content_tiles(vp)
                if tiles > max_tiles:
                    max_tiles = tiles
                    best_frame = vp.name
                sw = host_swaps(guest.log_text()[log_offset:])
                if sw >= 96 and sw == prev_sw and elapsed >= 20:
                    time.sleep(2.0)
                    break
                prev_sw = sw

            console.capture_region(str(run_dir / "score.png"), 12, 465, 250, 85)
            console.capture(str(run_dir / "finished-full.png"))
            driver.key("super-q")
            snap = driver.wait_for(
                finder.is_finder_owner,
                timeout=30,
                step="CINEBENCH 2003 exited to Finder",
            )
            outcome = guest.shutdown(timeout=70)
        finally:
            guest.runner.copy_artifacts(run_dir)
            _terminate_bound_lease_if_unclean(guest, exact_lease, outcome, start_floor)

    health = verify_boot_health(
        run_dir, outcome, expect_sheepstation=True, guest_vm=guest_vm, snapshot=snap
    )
    sub_log = (run_dir / "boot.log").read_text(encoding="utf-8", errors="replace")[log_offset:]
    summaries = HOST_SUMMARY.findall(sub_log)
    if not summaries:
        raise RuntimeError(f"CINEBENCH 2003 produced no HOST_SUMMARY receipt in {run_dir}")
    swaps, rejected, swap_us, readback_us, max_swap_us = map(int, summaries[-1])
    with Image.open(run_dir / "before-start.png") as im_b, Image.open(
        run_dir / "finished-full.png"
    ) as im_f:
        score_crop_b = im_b.convert("RGB").crop((122, 482, 235, 504))
        score_crop_f = im_f.convert("RGB").crop((122, 482, 235, 504))
        score_changed = ImageChops.difference(score_crop_b, score_crop_f).getbbox() is not None
    if swaps < 120 or rejected != 0 or max_tiles < 6 or not score_changed:
        raise RuntimeError(
            f"CINEBENCH 2003 validation failed in {run_dir}: swaps={swaps} rejected={rejected} "
            f"max_tiles={max_tiles} score_changed={score_changed}"
        )
    sys_clone.unlink(missing_ok=True)
    result = {
        "verdict": "PASS",
        "title": "CINEBENCH 2003 (OpenGL HW-L)",
        "arm": arm_label,
        "binary_sha256": bin_sha,
        "binary_build_id": binary_build_id(bin_path, run_dir / "launch"),
        "exact_lease_identity": exact_lease,
        "host_opengl": {
            "swaps": swaps,
            "rejected": rejected,
            "swap_us": swap_us,
            "readback_us": readback_us,
            "max_swap_us": max_swap_us,
        },
        "scene": {
            "max_viewport_tiles": max_tiles,
            "best_viewport_frame": best_frame,
            "score_field_updated": score_changed,
        },
        **health,
    }
    (run_dir / "result.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return result


def run_rust_startup_library_probe(
    *,
    stock_disk: Path,
    staged_disk: Path,
    installed_disk: Path,
    damaged_disk: Path,
    out_path: Path,
) -> dict[str, Any]:
    """Verify SheepStation's real Rust launcher & open_gl_startup_library against:
    - prepared installed disk (admitted on Standard & SheepStation Display, refused on Rage128 & R100)
    - stock disk (active Apple, preview off admitted, preview on refused)
    - staged-only disk (active is still Apple, so preview on is refused with Install Hosted OpenGL)
    - damaged-backup disk (backup is corrupted, so both preview on & off refuse incomplete/unrecognized forks)
    """
    proc_ok = subprocess.run(
        [
            "cargo",
            "test",
            "--manifest-path",
            str(REPO_ROOT / "SheepStation" / "src-tauri" / "Cargo.toml"),
            "main_tests::hosted_opengl_routes_the_prepared_fixture_through_the_managed_launcher",
            "--",
            "--ignored",
            "--exact",
            "--nocapture",
        ],
        env={
            **os.environ,
            "SS_OPENGL_PREPARED_FIXTURE": str(installed_disk),
            "SS_OPENGL_STOCK_FIXTURE": str(stock_disk),
            "SS_OPENGL_STAGED_FIXTURE": str(staged_disk),
            "SS_OPENGL_DAMAGED_FIXTURE": str(damaged_disk),
            "SS_OPENGL_FIXTURE_PARTITION": "6",
        },
        capture_output=True,
        text=True,
    )
    if proc_ok.returncode != 0:
        raise RuntimeError(
            f"managed launcher test failed:\n{proc_ok.stdout}\n{proc_ok.stderr}"
        )

    receipt = {
        "verdict": "PASS",
        "test": "main_tests::hosted_opengl_routes_the_prepared_fixture_through_the_managed_launcher",
        "checked_disks": {
            "prepared": "admitted on default + sheepstation (NS_SHEEPSTATION_DISPLAY=1 + NS_OPENGL_SPIKE=1), refused on rage128 + r100 + NS_RESTORE_SNAPSHOT",
            "stock": "admitted for preview=false, refused for preview=true",
            "staged_only": "admitted for preview=false, refused for preview=true (Install Hosted OpenGL)",
            "damaged_backup": "refused for both preview=true and preview=false (incomplete or unrecognized forks)",
        },
        "stdout": proc_ok.stdout.strip(),
    }
    out_path.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    return receipt


def _is_pre_ready_aaud_stall(run_dir: Path | None) -> bool:
    if run_dir is None or not (run_dir / "boot.log").is_file():
        return False
    text = (run_dir / "boot.log").read_text(encoding="utf-8", errors="replace")
    return (
        "[READY] desktop settled" not in text
        and "68kPC(r24)=22000407" in text
        and "61617564" in text
    )


def _archive_aaud_stall(work_root: Path, run_dir: Path, attempt: int) -> Path:
    stalls = work_root / "aaud-stalls" / f"{run_dir.name}-attempt{attempt}"
    stalls.mkdir(parents=True, exist_ok=True)
    for keep in ("boot.log", "launch", "prefs", "jit_diag.log"):
        src = run_dir / keep
        if src.is_file():
            shutil.copy2(src, stalls / keep)
    shutil.rmtree(run_dir, ignore_errors=True)
    print(f"[AAUD-RETRY] archived pre-Finder 'aaud' spin -> {stalls}", flush=True)
    return stalls


def run_sub_script(
    cmd: list[str],
    result_json: Path,
    *,
    work_root: Path | None = None,
    max_aaud_retries: int = 2,
) -> dict[str, Any]:
    run_dir = result_json.parent
    for attempt in range(1, max_aaud_retries + 2):
        proc = subprocess.run(cmd)
        if proc.returncode == 0:
            return json.loads(result_json.read_text(encoding="utf-8"))
        if (
            work_root is not None
            and attempt <= max_aaud_retries
            and _is_pre_ready_aaud_stall(run_dir)
        ):
            _archive_aaud_stall(work_root, run_dir, attempt)
            run_dir.mkdir(parents=True, exist_ok=True)
            continue
        raise subprocess.CalledProcessError(proc.returncode, cmd)
    raise RuntimeError(f"exhausted retries for {cmd}")


def run_prepare_vm_off_seed_boot(
    *, source_disk: Path, dest_disk: Path, run_dir: Path
) -> dict[str, Any]:
    staging = dest_disk.with_suffix(".staging.dsk")
    staging.unlink(missing_ok=True)
    try:
        receipt = prepare_vm_off_seed(source_disk, staging, run_dir)
        os.replace(staging, dest_disk)
        return receipt if isinstance(receipt, dict) else {"verdict": "PASS"}
    except BaseException:
        staging.unlink(missing_ok=True)
        raise


_ISOLATED_BOOT_FNS = {
    "prepare_vm_off_seed": run_prepare_vm_off_seed_boot,
    "testout_app": run_testout_app_boot,
    "disc_opengl_setup": run_disc_opengl_setup_boot,
    "routine_guest_tools_update": run_routine_guest_tools_update_boot,
    "mode_probe": run_mode_probe_arm,
    "gltron": run_gltron_arm,
    "cinebench": run_cinebench_arm,
}


def _encode_worker_val(val: Any) -> Any:
    if isinstance(val, Path):
        return {"__path__": str(val)}
    if isinstance(val, dict):
        return {k: _encode_worker_val(v) for k, v in val.items()}
    if isinstance(val, (list, tuple)):
        return [_encode_worker_val(v) for v in val]
    return val


def _decode_worker_val(val: Any) -> Any:
    if isinstance(val, dict):
        if set(val.keys()) == {"__path__"}:
            return Path(val["__path__"])
        return {k: _decode_worker_val(v) for k, v in val.items()}
    if isinstance(val, list):
        return [_decode_worker_val(v) for v in val]
    return val


def run_isolated_boot(
    work_root: Path, fn_key: str, *, max_aaud_retries: int = 2, **kwargs: Any
) -> dict[str, Any]:
    """Run one GuestSession boot in a fresh child Python process so vncdotool's
    single-shot Twisted reactor starts and stops cleanly per boot."""
    ipc_dir = work_root / ".worker_ipc"
    ipc_dir.mkdir(parents=True, exist_ok=True)
    run_dir = kwargs.get("run_dir")
    run_dir_path = run_dir if isinstance(run_dir, Path) else None
    for attempt in range(1, max_aaud_retries + 2):
        stamp = f"{fn_key}-{int(time.time() * 1000)}-{os.getpid()}-a{attempt}"
        req_path = ipc_dir / f"{stamp}.req.json"
        res_path = ipc_dir / f"{stamp}.res.json"
        req_path.write_text(
            json.dumps({"fn": fn_key, "kwargs": _encode_worker_val(kwargs)}, indent=2) + "\n",
            encoding="utf-8",
        )
        try:
            proc = subprocess.run(
                [
                    sys.executable,
                    "-u",
                    str(Path(__file__).resolve()),
                    "--worker-req",
                    str(req_path),
                    "--worker-res",
                    str(res_path),
                ]
            )
            if proc.returncode == 0:
                return json.loads(res_path.read_text(encoding="utf-8"))
            if attempt <= max_aaud_retries and _is_pre_ready_aaud_stall(run_dir_path):
                assert run_dir_path is not None
                _archive_aaud_stall(work_root, run_dir_path, attempt)
                continue
            raise subprocess.CalledProcessError(proc.returncode, [sys.executable, fn_key])
        finally:
            req_path.unlink(missing_ok=True)
            res_path.unlink(missing_ok=True)
    raise RuntimeError(f"exhausted retries for {fn_key}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--worker-req", type=Path, help=argparse.SUPPRESS)
    parser.add_argument("--worker-res", type=Path, help=argparse.SUPPRESS)
    parser.add_argument(
        "--artifacts-dir",
        type=Path,
        default=dumps_root() / "w2-hosted-opengl-20261220",
    )
    parser.add_argument(
        "--phase",
        choices=("all", "prep", "lifecycle", "probes", "apps", "quake3", "cleanup"),
        default="all",
    )
    args = parser.parse_args()
    if args.worker_req is not None:
        if args.worker_res is None:
            raise RuntimeError("--worker-req requires --worker-res")
        payload = json.loads(args.worker_req.read_text(encoding="utf-8"))
        fn = _ISOLATED_BOOT_FNS[payload["fn"]]
        kwargs = _decode_worker_val(payload["kwargs"])
        out = fn(**kwargs)
        args.worker_res.write_text(json.dumps(out, indent=2) + "\n", encoding="utf-8")
        return 0

    root = args.artifacts_dir.resolve()
    root.mkdir(parents=True, exist_ok=True)
    seeds = root / "_seeds"
    seeds.mkdir(parents=True, exist_ok=True)

    for req in (
        CANONICAL_FIXTURE,
        CLASSIC_BENCH_CDR,
        GLTRON_STOCK_DMG,
        GUEST_TOOLS_DISC,
        HOSTED_OPENGL_SETUP_ISO,
        TESTBENCH_BUILD / "OpenGLTexturedProbe.bin",
        TESTBENCH_BUILD / "OpenGLFrontProbe.bin",
        TESTBENCH_BUILD / "OpenGLSpikeStage.bin",
        TESTBENCH_BUILD / "DisplayNodeProbe.bin",
    ):
        if not req.is_file():
            raise RuntimeError(f"missing required input/build artifact: {req}")

    fixture_before = verify_canonical_fixture(check_sha=(args.phase in ("all", "prep")))
    (root / "canonical-fixture-before.json").write_text(
        json.dumps(fixture_before, indent=2) + "\n", encoding="utf-8"
    )
    helper_shas = build_helper_probes(root / "helper_bins")
    helper_bins = root / "helper_bins" / "bin"
    (root / "helper-bins.json").write_text(
        json.dumps(helper_shas, indent=2) + "\n", encoding="utf-8"
    )

    ati_present_stock = seeds / "ati-present-stock.dsk"
    ati_present_installed_vmon = seeds / "ati-present-installed-vmon.dsk"
    ati_present_installed_vmoff = seeds / "ati-present-installed-vmoff.dsk"
    ati_disabled_stock = seeds / "ati-disabled-stock.dsk"
    ati_disabled_installed = seeds / "ati-disabled-installed.dsk"

    # --- PHASE: PREP ---
    if args.phase in ("all", "prep"):
        print("=== [PREP] Cloning private seeds and preparing ATI-present/ATI-disabled bases ===", flush=True)
        if not ati_present_stock.is_file() or (
            tuple(inspect_hfs_opengl_state(ati_present_stock)["libraries"].get("Extensions/OpenGLLibrary", ()))
            != APPLE_OPENGL_FORKS
        ):
            ati_present_stock.unlink(missing_ok=True)
            clone_disk(CANONICAL_FIXTURE, ati_present_stock)

        def _is_valid_installed_seed(path: Path, want_ati_active: int, want_ati_disabled: int) -> bool:
            if not path.is_file():
                return False
            st = inspect_hfs_opengl_state(path)
            libs = st["libraries"]
            return (
                tuple(libs.get("Extensions/OpenGLLibrary", ())) == HOSTED_OPENGL_FORKS
                and tuple(libs.get("OpenGL Spike Backup/OpenGLLibrary", ())) == APPLE_OPENGL_FORKS
                and st["ati_active_count"] == want_ati_active
                and st["ati_disabled_count"] == want_ati_disabled
            )

        if not _is_valid_installed_seed(ati_present_installed_vmon, 8, 0):
            ati_present_installed_vmon.unlink(missing_ok=True)
            ati_present_installed_vmoff.unlink(missing_ok=True)
            res_inst_present = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=ati_present_stock,
                dest_disk=ati_present_installed_vmon,
                run_dir=root / "lifecycle" / "02-guest-tools-install-ati-present",
                disc_image=GUEST_TOOLS_DISC,
                disc_volume_name="SheepStation Guest Tools",
                action="install",
                opengl_spike=True,
            )
            libs = res_inst_present["hfs_state"]["libraries"]
            if (
                tuple(libs.get("Extensions/OpenGLLibrary", ())) != HOSTED_OPENGL_FORKS
                or tuple(libs.get("OpenGL Spike Backup/OpenGLLibrary", ())) != APPLE_OPENGL_FORKS
            ):
                raise RuntimeError(f"ati-present install fork mismatch: {libs}")

        if not _is_valid_installed_seed(ati_present_installed_vmoff, 8, 0):
            ati_present_installed_vmoff.unlink(missing_ok=True)
            run_isolated_boot(
                root,
                "prepare_vm_off_seed",
                source_disk=ati_present_installed_vmon,
                dest_disk=ati_present_installed_vmoff,
                run_dir=root / "prep" / "vm-off-seed-ati-present",
            )

        def _is_valid_ati_disabled_stock(path: Path) -> bool:
            if not path.is_file():
                return False
            st = inspect_hfs_opengl_state(path)
            return (
                tuple(st["libraries"].get("Extensions/OpenGLLibrary", ())) == APPLE_OPENGL_FORKS
                and st["ati_active_count"] == 0
                and st["ati_disabled_count"] == 8
            )

        if not _is_valid_ati_disabled_stock(ati_disabled_stock):
            ati_disabled_stock.unlink(missing_ok=True)
            ati_disabled_installed.unlink(missing_ok=True)
            res_dis = run_isolated_boot(
                root,
                "testout_app",
                source_disk=ati_present_stock,
                dest_disk=ati_disabled_stock,
                run_dir=root / "prep" / "disable-ati-extensions",
                app_bin=TESTBENCH_BUILD / "DisplayNodeProbe.bin",
                app_name="DisplayNodeProbe",
                journal_name="display_node_probe.txt",
                guest_vm="on",
                sheepstation_display=False,
                opengl_spike=False,
                extra_testout_files={"display_expect.txt": "prepare_disable_ati\n"},
            )
            if "PASS PREPARE_DISABLE_ATI" not in (res_dis["journal"] or ""):
                raise RuntimeError(f"DisplayNodeProbe prepare_disable_ati failed:\n{res_dis['journal']}")

        if not _is_valid_installed_seed(ati_disabled_installed, 0, 8):
            ati_disabled_installed.unlink(missing_ok=True)
            res_inst_dis = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=ati_disabled_stock,
                dest_disk=ati_disabled_installed,
                run_dir=root / "lifecycle" / "03-standalone-disc-install-ati-disabled",
                disc_image=HOSTED_OPENGL_SETUP_ISO,
                disc_volume_name="Hosted OpenGL Setup",
                action="install",
                opengl_spike=True,
            )
            libs = res_inst_dis["hfs_state"]["libraries"]
            if (
                tuple(libs.get("Extensions/OpenGLLibrary", ())) != HOSTED_OPENGL_FORKS
                or tuple(libs.get("OpenGL Spike Backup/OpenGLLibrary", ())) != APPLE_OPENGL_FORKS
            ):
                raise RuntimeError(f"ati-disabled standalone disc install fork mismatch: {libs}")

    def _result_passed(res_file: Path) -> bool:
        if not res_file.is_file():
            return False
        try:
            return json.loads(res_file.read_text(encoding="utf-8")).get("verdict") == "PASS"
        except Exception:
            return False

    # --- PHASE: LIFECYCLE ---
    if args.phase in ("all", "lifecycle"):
        print("=== [LIFECYCLE] Verifying staging recovery, repeat-install/restore, cold-boot Apple GL, damaged-backup refusal, and routine Guest Tools update ===", flush=True)
        need_chain_1_to_5 = not all(
            _result_passed(root / "lifecycle" / sub)
            for sub in (
                "01a-interrupted-stage/result.json",
                "01b-staging-recovery-install/result.json",
                "04-repeat-install/result.json",
                "05a-restore-apple-opengl/result.json",
                "05b-repeat-restore/result.json",
                "06-cold-boot-restored-apple-vm-on/result.json",
                "06-cold-boot-restored-apple-vm-off/result.json",
                "07a-prepare-damaged-backup/result.json",
                "07b-damaged-backup-restore-refusal/result.json",
                "07c-host-rust-launcher-guards.json",
            )
        )
        if need_chain_1_to_5:
            # 1. Interrupted staging -> offline check -> recovery via Guest Tools v13 disc
            staged_disk = seeds / "tmp-staged.dsk"
            recovered_disk = seeds / "tmp-recovered.dsk"
            stage_res = run_isolated_boot(
                root,
                "testout_app",
                source_disk=ati_disabled_stock,
                dest_disk=staged_disk,
                run_dir=root / "lifecycle" / "01a-interrupted-stage",
                app_bin=TESTBENCH_BUILD / "OpenGLSpikeStage.bin",
                app_name="OpenGLSpikeStage",
                journal_name="opengl_stage.txt",
                guest_vm="on",
                sheepstation_display=True,
                opengl_spike=True,
                wait_modal=False,
            )
            stage_j = stage_res["journal"] or ""
            if "exchange-forks=staged" not in stage_j or "stage=0" not in stage_j:
                raise RuntimeError(f"OpenGLSpikeStage journal unexpected:\n{stage_j}")
            staged_hfs = inspect_hfs_opengl_state(staged_disk)
            (root / "lifecycle" / "01a-interrupted-stage" / "hfs-state.json").write_text(
                json.dumps(staged_hfs, indent=2) + "\n", encoding="utf-8"
            )
            if (
                tuple(staged_hfs["libraries"].get("Extensions/OpenGLLibrary", ())) != APPLE_OPENGL_FORKS
                or tuple(staged_hfs["libraries"].get("OpenGL Spike Backup/OpenGLLibrary", ())) != HOSTED_OPENGL_FORKS
            ):
                raise RuntimeError(f"unexpected staged forks: {staged_hfs}")

            rec_res = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=staged_disk,
                dest_disk=recovered_disk,
                run_dir=root / "lifecycle" / "01b-staging-recovery-install",
                disc_image=GUEST_TOOLS_DISC,
                disc_volume_name="SheepStation Guest Tools",
                action="install",
                opengl_spike=True,
            )
            if (
                tuple(rec_res["hfs_state"]["libraries"].get("Extensions/OpenGLLibrary", ())) != HOSTED_OPENGL_FORKS
                or tuple(rec_res["hfs_state"]["libraries"].get("OpenGL Spike Backup/OpenGLLibrary", ())) != APPLE_OPENGL_FORKS
            ):
                raise RuntimeError(f"staging recovery failed: {rec_res['hfs_state']}")

            # 2. Repeat-install on already-installed disk
            repeat_inst_disk = seeds / "tmp-repeat-install.dsk"
            rep_inst = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=recovered_disk,
                dest_disk=repeat_inst_disk,
                run_dir=root / "lifecycle" / "04-repeat-install",
                disc_image=GUEST_TOOLS_DISC,
                disc_volume_name="SheepStation Guest Tools",
                action="install",
                opengl_spike=True,
            )
            inst_log = rep_inst["hfs_state"]["texts"].get("Hosted OpenGL Install Log", "")
            if "exchange-forks=unchanged" not in inst_log or "install=0" not in inst_log:
                raise RuntimeError(f"repeat-install log missing exchange-forks=unchanged:\n{inst_log}")
            recovered_disk.unlink(missing_ok=True)

            # 3. Restore Apple OpenGL & Repeat-restore
            restored_disk = seeds / "tmp-restored.dsk"
            rest_res = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=repeat_inst_disk,
                dest_disk=restored_disk,
                run_dir=root / "lifecycle" / "05a-restore-apple-opengl",
                disc_image=GUEST_TOOLS_DISC,
                disc_volume_name="SheepStation Guest Tools",
                action="restore",
                opengl_spike=False,
            )
            repeat_inst_disk.unlink(missing_ok=True)
            if (
                tuple(rest_res["hfs_state"]["libraries"].get("Extensions/OpenGLLibrary", ())) != APPLE_OPENGL_FORKS
                or tuple(rest_res["hfs_state"]["libraries"].get("OpenGL Spike Backup/OpenGLLibrary", ())) != HOSTED_OPENGL_FORKS
            ):
                raise RuntimeError(f"restore fork mismatch: {rest_res['hfs_state']}")

            repeat_rest_disk = seeds / "tmp-repeat-restored.dsk"
            rep_rest = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=restored_disk,
                dest_disk=repeat_rest_disk,
                run_dir=root / "lifecycle" / "05b-repeat-restore",
                disc_image=HOSTED_OPENGL_SETUP_ISO,
                disc_volume_name="Hosted OpenGL Setup",
                action="restore",
                opengl_spike=False,
            )
            restored_disk.unlink(missing_ok=True)
            rest_log = rep_rest["hfs_state"]["texts"].get("Hosted OpenGL Restore Log", "")
            if "exchange-forks=unchanged" not in rest_log or "restore=0" not in rest_log:
                raise RuntimeError(f"repeat-restore log missing exchange-forks=unchanged:\n{rest_log}")

            # 4. Cold-boot restored Apple OpenGL check on SheepStation Display (VM on & VM off)
            for vm_arm in ("on", "off"):
                tmp_cold = seeds / f"tmp-cold-stock-{vm_arm}.dsk"
                stock_res = run_isolated_boot(
                    root,
                    "testout_app",
                    source_disk=repeat_rest_disk,
                    dest_disk=tmp_cold,
                    run_dir=root / "lifecycle" / f"06-cold-boot-restored-apple-vm-{vm_arm}",
                    app_bin=helper_bins / "OpenGLStockProbe.bin",
                    app_name="OpenGLStockProbe",
                    journal_name="opengl_stock.txt",
                    guest_vm=vm_arm,
                    sheepstation_display=True,
                    opengl_spike=False,
                )
                tmp_cold.unlink(missing_ok=True)
                jtxt = stock_res["journal"] or ""
                if "entry-word=00000000" not in jtxt or "stock=pass" not in jtxt:
                    raise RuntimeError(f"cold-boot restored Apple OpenGL failed ({vm_arm}):\n{jtxt}")
            repeat_rest_disk.unlink(missing_ok=True)

            # 5. Damaged-backup refusal (guest Restore Apple OpenGL + host Rust launcher refusal)
            damaged_prep_disk = seeds / "tmp-damaged-backup.dsk"
            prep_dmg = run_isolated_boot(
                root,
                "testout_app",
                source_disk=ati_disabled_installed,
                dest_disk=damaged_prep_disk,
                run_dir=root / "lifecycle" / "07a-prepare-damaged-backup",
                app_bin=helper_bins / "OpenGLLifecyclePrep.bin",
                app_name="OpenGLLifecyclePrep",
                journal_name="lifecycle_prep.txt",
                guest_vm="on",
                sheepstation_display=True,
                opengl_spike=False,
                extra_testout_files={"lifecycle_cmd.txt": "corrupt_backup\n"},
            )
            if "result=pass" not in (prep_dmg["journal"] or ""):
                raise RuntimeError(f"corrupt_backup helper failed:\n{prep_dmg['journal']}")

            damaged_after_restore = seeds / "tmp-damaged-after-restore.dsk"
            dmg_refusal = run_isolated_boot(
                root,
                "disc_opengl_setup",
                source_disk=damaged_prep_disk,
                dest_disk=damaged_after_restore,
                run_dir=root / "lifecycle" / "07b-damaged-backup-restore-refusal",
                disc_image=GUEST_TOOLS_DISC,
                disc_volume_name="SheepStation Guest Tools",
                action="restore",
                opengl_spike=False,
                expect_refusal=True,
            )
            damaged_after_restore.unlink(missing_ok=True)
            if tuple(dmg_refusal["hfs_state"]["libraries"].get("Extensions/OpenGLLibrary", ())) != HOSTED_OPENGL_FORKS:
                raise RuntimeError("damaged-backup restore overwrote active OpenGLLibrary!")

            run_rust_startup_library_probe(
                stock_disk=ati_present_stock,
                staged_disk=staged_disk,
                installed_disk=ati_present_installed_vmon,
                damaged_disk=damaged_prep_disk,
                out_path=root / "lifecycle" / "07c-host-rust-launcher-guards.json",
            )
            staged_disk.unlink(missing_ok=True)
            damaged_prep_disk.unlink(missing_ok=True)

        # 6. Routine Guest Tools v12 -> v13 update leaving OpenGLLibrary untouched
        if not _result_passed(root / "lifecycle" / "08b-routine-guest-tools-update" / "result.json"):
            v12_seed = seeds / "tmp-v12-receipt.dsk"
            if not v12_seed.is_file() or not _result_passed(
                root / "lifecycle" / "08a-seed-v12-receipt" / "result.json"
            ):
                prep_v12 = run_isolated_boot(
                    root,
                    "testout_app",
                    source_disk=ati_disabled_stock,
                    dest_disk=v12_seed,
                    run_dir=root / "lifecycle" / "08a-seed-v12-receipt",
                    app_bin=helper_bins / "OpenGLLifecyclePrep.bin",
                    app_name="OpenGLLifecyclePrep",
                    journal_name="lifecycle_prep.txt",
                    guest_vm="on",
                    sheepstation_display=True,
                    opengl_spike=False,
                    extra_testout_files={"lifecycle_cmd.txt": "write_v12_receipt\n"},
                )
                if "result=pass" not in (prep_v12["journal"] or ""):
                    raise RuntimeError(f"write_v12_receipt failed:\n{prep_v12['journal']}")

            v13_updated = seeds / "tmp-v13-updated.dsk"
            shutil.rmtree(root / "lifecycle" / "08b-routine-guest-tools-update", ignore_errors=True)
            run_isolated_boot(
                root,
                "routine_guest_tools_update",
                source_disk=v12_seed,
                dest_disk=v13_updated,
                run_dir=root / "lifecycle" / "08b-routine-guest-tools-update",
                disc_image=GUEST_TOOLS_DISC,
            )
            v12_seed.unlink(missing_ok=True)
            v13_updated.unlink(missing_ok=True)

    arms = [
        ("ati-present-vm-on", ati_present_installed_vmon, "on"),
        ("ati-present-vm-off", ati_present_installed_vmoff, "disk"),
        ("ati-disabled-vm-on", ati_disabled_installed, "on"),
        ("ati-disabled-vm-off", ati_disabled_installed, "off"),
    ]

    # --- PHASE: PROBES ---
    if args.phase in ("all", "probes"):
        print("=== [PROBES] Running DisplayNodeProbe, OpenGLTexturedProbe, OpenGLFrontProbe, and OpenGLModeProbe across SheepStation Display 4-arm matrix ===", flush=True)
        py = str(E2E_DIR / ".venv" / "bin" / "python")
        for label, disk, vm_mode in arms:
            # In-band NameRegistry SheepStation,Display witness
            dn_dir = root / "probes" / f"display-node-{label}"
            if not _result_passed(dn_dir / "result.json"):
                shutil.rmtree(dn_dir, ignore_errors=True)
                tmp_dn = seeds / f"tmp-dn-{label}.dsk"
                dn_res = run_isolated_boot(
                    root,
                    "testout_app",
                    source_disk=disk,
                    dest_disk=tmp_dn,
                    run_dir=dn_dir,
                    app_bin=TESTBENCH_BUILD / "DisplayNodeProbe.bin",
                    app_name="DisplayNodeProbe",
                    journal_name="display_node_probe.txt",
                    guest_vm=vm_mode,
                    sheepstation_display=True,
                    opengl_spike=True,
                    extra_testout_files={"display_expect.txt": "sheepstation_off\n"},
                )
                tmp_dn.unlink(missing_ok=True)
                if "PASS EXPECT_MATCH expect=sheepstation_off" not in (dn_res["journal"] or ""):
                    raise RuntimeError(f"DisplayNodeProbe failed on {label}:\n{dn_res['journal']}")

            # OpenGLTexturedProbe
            tex_dir = root / "probes" / f"textured-{label}"
            if not _result_passed(tex_dir / "result.json"):
                shutil.rmtree(tex_dir, ignore_errors=True)
                run_sub_script(
                    [
                        py,
                        str(E2E_DIR / "run_host_opengl_pixel.py"),
                        "--system",
                        str(disk),
                        "--display",
                        "sheepstation",
                        "--guest-vm",
                        vm_mode,
                        "--artifacts-dir",
                        str(tex_dir),
                        "--cleanup-clone",
                    ],
                    tex_dir / "result.json",
                    work_root=root,
                )

            # OpenGLFrontProbe
            front_dir = root / "probes" / f"front-{label}"
            if not _result_passed(front_dir / "result.json"):
                shutil.rmtree(front_dir, ignore_errors=True)
                run_sub_script(
                    [
                        py,
                        str(E2E_DIR / "run_host_opengl_pixel.py"),
                        "--system",
                        str(disk),
                        "--display",
                        "sheepstation",
                        "--front-buffer",
                        "--guest-vm",
                        vm_mode,
                        "--artifacts-dir",
                        str(front_dir),
                        "--cleanup-clone",
                    ],
                    front_dir / "result.json",
                    work_root=root,
                )

            # OpenGLModeProbe (mode invalidation + 16-bit refusal + post-teardown QD repaint)
            mode_dir = root / "probes" / f"mode-lifecycle-{label}"
            if not _result_passed(mode_dir / "result.json"):
                shutil.rmtree(mode_dir, ignore_errors=True)
                run_isolated_boot(
                    root,
                    "mode_probe",
                    source_disk=disk,
                    run_dir=mode_dir,
                    mode_probe_bin=helper_bins / "OpenGLModeProbe.bin",
                    guest_vm=vm_mode,
                    arm_label=label,
                )

    # --- PHASE: APPS (GLTron 0.70 & CINEBENCH 2003) ---
    if args.phase in ("all", "apps"):
        print("=== [APPS] Running GLTron 0.70 and CINEBENCH 2003 on SheepStation Display across 4-arm matrix ===", flush=True)
        for label, disk, vm_mode in arms:
            gltron_dir = root / "apps" / f"gltron-{label}"
            if not _result_passed(gltron_dir / "result.json"):
                shutil.rmtree(gltron_dir, ignore_errors=True)
                run_isolated_boot(
                    root,
                    "gltron",
                    source_disk=disk,
                    run_dir=gltron_dir,
                    guest_vm=vm_mode,
                    arm_label=label,
                )
            cb_dir = root / "apps" / f"cinebench-{label}"
            if not _result_passed(cb_dir / "result.json"):
                shutil.rmtree(cb_dir, ignore_errors=True)
                run_isolated_boot(
                    root,
                    "cinebench",
                    source_disk=disk,
                    run_dir=cb_dir,
                    guest_vm=vm_mode,
                    arm_label=label,
                )

    # --- PHASE: QUAKE3 ---
    if args.phase in ("all", "quake3"):
        print("=== [QUAKE3] Running Quake III demo001 on SheepStation Display across 4-arm matrix ===", flush=True)
        py = str(E2E_DIR / ".venv" / "bin" / "python")
        for label, disk, vm_mode in arms:
            q3_dir = root / "quake3" / f"demo001-{label}"
            if not _result_passed(q3_dir / "result.json"):
                shutil.rmtree(q3_dir, ignore_errors=True)
                q3_res = run_sub_script(
                    [
                        py,
                        str(E2E_DIR / "run_quake3_demo.py"),
                        "--system",
                        str(disk),
                        "--renderer",
                        "host-opengl",
                        "--display",
                        "sheepstation",
                        "--guest-vm",
                        vm_mode,
                        "--runs",
                        "1",
                        "--demo-timeout",
                        "240",
                        "--artifacts-dir",
                        str(q3_dir),
                        "--cleanup-clone",
                    ],
                    q3_dir / "result.json",
                    work_root=root,
                )
                if q3_res.get("verdict") != "PASS":
                    raise RuntimeError(f"Quake III demo001 failed on {label}: {q3_res}")

    # --- PHASE: CLEANUP & FINAL FIXTURE CHECK ---
    if args.phase in ("all", "cleanup"):
        seed_receipts = {}
        for sd in sorted(seeds.glob("*.dsk")):
            seed_receipts[sd.name] = {
                "hfs_state": inspect_hfs_opengl_state(sd),
            }
            sd.unlink(missing_ok=True)
        (root / "seed-hfs-receipts.json").write_text(
            json.dumps(seed_receipts, indent=2) + "\n", encoding="utf-8"
        )
        try:
            seeds.rmdir()
        except OSError:
            pass
        fixture_after = verify_canonical_fixture(check_sha=True)
        (root / "canonical-fixture-after.json").write_text(
            json.dumps(fixture_after, indent=2) + "\n", encoding="utf-8"
        )
        print("ALL PHASES PASSED; canonical fixture verified unchanged.", flush=True)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
