import { expect } from "@wdio/globals";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { titleFromFileName, volumeNameFor } from "../../../src/shared/disc-titles.ts";
import { captureSdl3FramePixels, inspectRgbaDiversity } from "../console-frame-probe.ts";
import { waitForSdl3RunningPanel } from "../console-transport.ts";
import {
  freshClick,
  freshSetValue,
  waitForFreshDisplayed,
  waitForFreshEnabled,
} from "../fresh-element.ts";
import { readManifest } from "../library-manifest.ts";
import { nativeGoldenGuest } from "../native-guest-contract.ts";
import { isRunningVmState } from "../vm-row-state.ts";
import { focusMacList, focusMacSettings } from "../workspace.ts";

interface WritableVolumeStatusItem {
  path: string;
  kind: string;
  label: string;
  readOnly: boolean;
  attachAtStart: boolean;
  handedOver: boolean;
  handoverDir: string | null;
  bytes: number;
  present: boolean;
  mountState: string;
  hostWindow: boolean;
  drive: number;
  volumeName: string;
  sessionOnly: boolean;
}

interface WritableVolumesStatus {
  supported: boolean;
  reason: string | null;
  running: boolean;
  measured: boolean;
  driverOpen: boolean;
  refnum: number;
  windowRefusals: number;
  armedAtLaunch: boolean;
  hasWorkDisk: boolean;
  volumes: WritableVolumeStatusItem[];
}

function fileSha256(filePath: string): string {
  const result = spawnSync("shasum", ["-a", "256", filePath], { encoding: "utf8" });
  if (result.status !== 0) {
    throw new Error(`shasum failed on ${filePath}: ${result.stderr}`);
  }
  return result.stdout.trim().split(/\s+/)[0];
}

function phaseArtifactRoot(library: string): string {
  return process.env.NS_PHASE_ARTIFACT_ROOT ?? path.join(path.dirname(library), "artifacts");
}

function volumesOnDisk(vmDir: string): string[] {
  const dir = path.join(vmDir, "volumes");
  if (!fs.existsSync(dir)) return [];
  return fs.readdirSync(dir).filter((name) => !name.startsWith(".")).sort();
}

describe("SheepStation 9.2.2 media coexistence and lifecycle (#1009)", () => {
  const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "";
  const guest = nativeGoldenGuest(process.env.NS_SILICONSHEEP_UI_TEST_GUEST_RELEASE);

  const runTest = phase === "media-lifecycle" ? it : it.skip;

  let vmId = "";
  let library = "";

  const vmStateElement = () => $(`.vm-row[data-id="${vmId}"] .vm-row__state`);

  const acceptStartupGraphics = async () => {
    const profiles = readManifest(library);
    const profile = profiles.find((entry) => entry.id === vmId);
    if (!profile) throw new Error(`Profile ${vmId} missing from manifest`);
    if (profile.machine_target !== "newworld" || profile.graphics_choice_remembered === true) return;
    await waitForFreshDisplayed("#graphics-start-modal", { timeout: 15_000 });
    await freshClick('#graphics-start-modal [data-modal="start"]');
    await browser.waitUntil(async () => !(await $("#graphics-start-modal").isExisting()), {
      timeout: 15_000,
    });
  };

  const getWritableVolumes = async (): Promise<WritableVolumesStatus> => {
    return browser.execute(async (id: string) => {
      const api = (window as unknown as {
        __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
      }).__TAURI_INTERNALS__;
      return await api.invoke("get_writable_volumes", { id });
    }, vmId) as Promise<WritableVolumesStatus>;
  };

  const launchAndWaitReady = async (
    label: string,
    previousLog: string,
  ): Promise<{ activeLog: string; text: string }> => {
    const activeLogLink = path.join(library, vmId, "last_run.log");
    const launchedAt = Date.now();
    await focusMacList();
    await waitForFreshDisplayed(`button[data-action="launch"][data-id="${vmId}"]`, {
      what: `${label} Start button`,
    });
    await freshClick(`button[data-action="launch"][data-id="${vmId}"]`, {
      what: `${label} Start button`,
    });
    await acceptStartupGraphics();
    await browser.waitUntil(async () => isRunningVmState(await (await vmStateElement()).getText()), {
      timeout: 30_000,
      timeoutMsg: `${label} did not enter Running state`,
    });

    let activeLog = "";
    let logText = "";
    await browser.waitUntil(async () => {
      try {
        const candidate = fs.realpathSync(activeLogLink);
        if (candidate === previousLog || fs.statSync(candidate).mtimeMs < launchedAt - 2_000) {
          return false;
        }
        const text = fs.readFileSync(candidate, "utf8");
        if (!text.includes("[READY] desktop settled")) return false;
        activeLog = candidate;
        logText = text;
        return true;
      } catch {
        return false;
      }
    }, {
      timeout: 480_000,
      interval: 500,
      timeoutMsg: `${label} did not reach [READY] desktop settled in boot log`,
    });

    expect(logText).toContain("[SYSV] osVersion=0x0922");
    expect(logText).not.toContain("dsLineFErr");

    await waitForSdl3RunningPanel(vmId, 45_000);
    await browser.waitUntil(async () => {
      try {
        const sample = await captureSdl3FramePixels(vmId, { targetWidth: 160, targetHeight: 120 });
        return sample.width > 0 && sample.height > 0 && inspectRgbaDiversity(sample.rgba).hasPixels;
      } catch {
        return false;
      }
    }, {
      timeout: 45_000,
      interval: 250,
      timeoutMsg: `${label} SDL3 framebuffer did not appear`,
    });
    return { activeLog, text: logText };
  };

  const waitForVolumesMounted = async (
    expected: Array<{ label: string; sessionOnly: boolean }>,
    what: string,
  ): Promise<WritableVolumesStatus> => {
    let lastStatus: WritableVolumesStatus | null = null;
    try {
      await browser.waitUntil(async () => {
        try {
          lastStatus = await getWritableVolumes();
          if (!lastStatus.running || !lastStatus.armedAtLaunch || !lastStatus.driverOpen) {
            return false;
          }
          if (lastStatus.volumes.length !== expected.length) return false;
          return expected.every((exp) => lastStatus!.volumes.some((vol) =>
            vol.label === exp.label
            && vol.sessionOnly === exp.sessionOnly
            && vol.present
            && vol.mountState === "mounted"
            && !vol.handedOver
            && !vol.hostWindow,
          ));
        } catch {
          return false;
        }
      }, {
        timeout: 90_000,
        interval: 250,
        timeoutMsg: () => `${what}: volumes did not converge to mounted (${JSON.stringify(lastStatus)})`,
      });
    } catch (error) {
      let inspectorNotes = "";
      try {
        const insp = await browser.execute(async (id: string) => {
          const api = (window as unknown as {
            __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
          }).__TAURI_INTERNALS__;
          return await api.invoke("get_vm_inspector", { id });
        }, vmId) as { signals?: Array<{ kind: string; payload: string }> };
        const warns = (insp.signals ?? []).filter((s) => s.kind === "WARN").slice(-10);
        if (warns.length > 0) {
          inspectorNotes = `; inspectorWarnings=${JSON.stringify(warns.map((w) => w.payload))}`;
        }
      } catch { /* best-effort */ }
      throw new Error(
        `${(error as Error).message}${inspectorNotes}`,
      );
    }
    return lastStatus!;
  };

  const waitForBootCdMounted = async (activeLog: string, what: string) => {
    await browser.waitUntil(async () => {
      const text = fs.readFileSync(activeLog, "utf8");
      return text.includes("[ATAPI] backend:")
        && /\[DISK-CLASSIC\] post-mount vcb#\d+ drive=\d+ refnum=-\d+ sig=0x4244 name='Mac OS 9\.2\.2'/.test(text);
    }, {
      timeout: 30_000,
      interval: 250,
      timeoutMsg: `${what}: persisted ATAPI CD did not mount on relaunch`,
    });
  };

  const shutDownAndWaitStopped = async (what: string, activeLog?: string) => {
    await focusMacList();
    if (!(await $('#context-menu button[data-action="stop"]').isExisting())) {
      await freshClick(`button[data-action="vm-actions"][data-id="${vmId}"]`, {
        what: `${what} Actions`,
      });
    }
    await freshClick('#context-menu button[data-action="stop"]', { what });
    try { await browser.acceptAlert(); } catch { /* noop */ }
    await browser.waitUntil(async () => (await (await vmStateElement()).getText()) === "Stopped", {
      timeout: 120_000,
      interval: 250,
      timeoutMsg: `${what}: VM did not stop cleanly`,
    });
    if (activeLog) {
      const verdictPath = path.join(path.dirname(activeLog), "verdict");
      if (fs.existsSync(verdictPath)) {
        const verdict = fs.readFileSync(verdictPath, "utf8");
        expect(verdict).toMatch(/^exit=0$/m);
      }
    }
  };

  const forceStopAndWaitStopped = async (what: string) => {
    await focusMacList();
    if (!(await $('#context-menu button[data-action="force-stop"]').isExisting())) {
      await freshClick(`button[data-action="vm-actions"][data-id="${vmId}"]`, {
        what: `${what} Actions`,
      });
    }
    await freshClick('#context-menu button[data-action="force-stop"]', { what });
    await waitForFreshDisplayed("#force-stop-modal", { timeout: 15_000 });
    await freshClick('#force-stop-modal [data-modal="force-stop"]', {
      what: `${what} confirm`,
    });
    await browser.waitUntil(async () => !(await $("#force-stop-modal").isExisting()), {
      timeout: 15_000,
    });
    await browser.waitUntil(async () => (await (await vmStateElement()).getText()) === "Stopped", {
      timeout: 60_000,
      interval: 250,
      timeoutMsg: `${what}: VM did not stop after Force Stop`,
    });
  };

  afterEach(async () => {
    if (phase !== "media-lifecycle" || !vmId) return;
    try {
      await focusMacList();
      if (isRunningVmState(await (await vmStateElement()).getText())) {
        await shutDownAndWaitStopped("afterEach cleanup Shut Down");
      }
    } catch {
      try {
        await forceStopAndWaitStopped("afterEach cleanup Force Stop");
      } catch { /* best-effort cleanup */ }
    }
  });

  runTest("qualifies B1 session-only, B2 remembered persistence, and B3 force-stop/crash scrub", async () => {
    library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const iso = fs.realpathSync(path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_ISO!));
    const sessionDisk = fs.realpathSync(path.resolve(process.env.NS_MEDIA_SESSION_DISK!));
    const persistDisk = fs.realpathSync(path.resolve(process.env.NS_MEDIA_PERSIST_DISK!));
    const sessionLabel = volumeNameFor(titleFromFileName(path.basename(sessionDisk)));
    const persistLabel = volumeNameFor(titleFromFileName(path.basename(persistDisk)));
    const markerFile = fs.realpathSync(path.resolve(process.env.NS_MEDIA_MARKER_FILE!));
    const artifacts = phaseArtifactRoot(library);
    fs.mkdirSync(artifacts, { recursive: true });

    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    vmId = manifest[0].id as string;
    const vmDir = path.join(library, vmId);

    await focusMacList();
    await browser.waitUntil(async () => {
      try {
        const meta = await $(`.vm-row[data-id="${vmId}"] .vm-row__meta`).getText();
        return meta.includes(guest.name);
      } catch {
        return false;
      }
    }, { timeout: 30_000, timeoutMsg: "Imported 9.2.2 Mac did not appear in Library" });

    // Setup: Create a persistent Work Disk via Settings -> Storage so B1/B2/B3 have Work Disk #1.
    await freshClick(`button[data-action="settings"][data-id="${vmId}"]`, {
      what: "Open Settings for Work Disk creation",
    });
    await focusMacSettings(vmId);
    await freshClick('.console-settings__nav [data-action="switch-section"][data-section="work-disk"]', {
      what: "Work Disk section",
    });
    await waitForFreshDisplayed('button[data-action="create-work-disk"]', { timeout: 15_000 });
    await freshClick('button[data-action="create-work-disk"]', { what: "Create Work Disk" });
    await waitForFreshDisplayed("#work-disk-modal", { timeout: 15_000 });
    await freshSetValue("#work-disk-name", "WorkDisk", { what: "Work Disk name" });
    await freshSetValue("#work-disk-size", "32", { what: "Work Disk size" });
    await freshClick('#work-disk-modal [data-modal="create"]', { what: "Create Work Disk confirm" });
    await browser.waitUntil(async () => !(await $("#work-disk-modal").isExisting()), {
      timeout: 60_000,
      timeoutMsg: "Work Disk modal did not finish creation",
    });
    await browser.closeWindow();
    await focusMacList();

    // =========================================================================
    // Journey B1: "Use for this session" -> shut down -> relaunch absent (Work Disk + CD remain)
    // =========================================================================
    const b1Boot = await launchAndWaitReady("B1 initial boot", "");
    // Wait for WorkDisk's post-READY `.Disk` idle-seam settle (~15s) to finish mounting before
    // attaching a 2nd writable disk so activeWritableCount >= 1 authentically triggers the modal.
    await waitForVolumesMounted([{ label: "WorkDisk", sessionOnly: false }], "B1 WorkDisk settle");
    await waitForSdl3RunningPanel(vmId);

    // Insert ATAPI CD through Library running-Mac Optical menu.
    const insertMarkersBefore = (fs.readFileSync(b1Boot.activeLog, "utf8").match(/\[ATAPI-MEDIA\] inserted/g) || []).length;
    const opticalPicker = await browser.tauri.mock("plugin:dialog|open");
    await opticalPicker.mockResolvedValue(iso);
    await freshClick('[data-action="device-menu"][data-device="optical"]');
    await freshClick('button[data-action="insert-runtime-optical"]');
    await waitForSdl3RunningPanel(vmId);
    await browser.waitUntil(async () => {
      const text = fs.readFileSync(b1Boot.activeLog, "utf8");
      return (text.match(/\[ATAPI-MEDIA\] inserted/g) || []).length > insertMarkersBefore
        && typeof readManifest(library)[0]?.runtime_optical_media === "string"
        && readManifest(library)[0]?.runtime_optical_media !== "";
    }, { timeout: 120_000, interval: 250, timeoutMsg: "ATAPI CD did not insert cleanly in B1" });
    await opticalPicker.mockRestore();

    // Attach 2nd writable disk via Library running-Mac Work Disk menu -> "Use for this session".
    const consoleDiskPicker = await browser.tauri.mock("plugin:dialog|open");
    await consoleDiskPicker.mockResolvedValue(sessionDisk);
    await freshClick('[data-action="device-menu"][data-device="work-disk"]', {
      what: "Library running Work Disk menu",
    });
    await waitForFreshDisplayed('#context-menu button[data-action="attach-writable-disk-image"]', {
      timeout: 10_000,
    });
    await freshClick('#context-menu button[data-action="attach-writable-disk-image"]', {
      what: "Library Attach Writable Disk Image",
    });
    await waitForSdl3RunningPanel(vmId);
    await waitForFreshDisplayed("#writable-persistence-modal", {
      timeout: 30_000,
      what: "B1 persistence prompt modal",
    });
    await freshClick('#writable-persistence-modal [data-modal="session"]', {
      what: "Use for this session",
    });
    await browser.waitUntil(async () => !(await $("#writable-persistence-modal").isExisting()), {
      timeout: 30_000,
      timeoutMsg: "B1 persistence modal did not close",
    });
    await consoleDiskPicker.mockRestore();

    const b1Status = await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: sessionLabel, sessionOnly: true },
      ],
      "Journey B1 live mount",
    );
    const b1SessionVol = b1Status.volumes.find((v) => v.sessionOnly)!;
    // Open Settings momentarily to confirm host handover is disabled on session-only disks.
    await focusMacList();
    await freshClick(`button[data-action="settings"][data-id="${vmId}"]`);
    await focusMacSettings(vmId);
    await freshClick('.console-settings__nav [data-action="switch-section"][data-section="work-disk"]');
    await waitForFreshDisplayed(
      `button[data-action="hand-over-volume"][data-volume="${b1SessionVol.path}"]`,
      { timeout: 15_000 },
    );
    const sessionHandoverDisabled = await $(
      `button[data-action="hand-over-volume"][data-volume="${b1SessionVol.path}"]`,
    ).getAttribute("disabled");
    expect(sessionHandoverDisabled).not.toBeNull();
    await browser.closeWindow();

    await waitForSdl3RunningPanel(vmId);
    await browser.saveScreenshot(path.join(artifacts, "b1-3volumes-mounted.png"));

    await shutDownAndWaitStopped("B1 Shut Down", b1Boot.activeLog);

    const afterB1Manifest = readManifest(library)[0] as {
      writable_volumes: Array<{ label: string; session_only?: boolean }>;
      runtime_optical_media?: string;
    };
    expect(afterB1Manifest.writable_volumes.map((v) => v.label)).toEqual(["WorkDisk"]);
    expect(volumesOnDisk(vmDir)).toEqual(["work.dsk"]);
    expect(Boolean(afterB1Manifest.runtime_optical_media)).toBe(true);

    // Relaunch B1 verify: SessionDisk absent, WorkDisk + CD remain.
    const b1Relaunch = await launchAndWaitReady("B1 relaunch", b1Boot.activeLog);
    await waitForVolumesMounted([{ label: "WorkDisk", sessionOnly: false }], "B1 relaunch");
    await waitForBootCdMounted(b1Relaunch.activeLog, "B1 relaunch");
    await browser.saveScreenshot(path.join(artifacts, "b1-relaunch-pruned.png"));

    // =========================================================================
    // Journey B2: "Remember for future launches" -> Session 1 file -> relaunch all 3 intact
    // =========================================================================
    await focusMacList();
    await freshClick(`button[data-action="settings"][data-id="${vmId}"]`, {
      what: "Open Settings for B2 Attach Writable Disk Image",
    });
    await focusMacSettings(vmId);
    await freshClick('.console-settings__nav [data-action="switch-section"][data-section="work-disk"]');
    await waitForFreshEnabled('button[data-action="attach-writable-disk-image"]');

    const settingsDiskPicker = await browser.tauri.mock("plugin:dialog|open");
    await settingsDiskPicker.mockResolvedValue(persistDisk);
    await freshClick('button[data-action="attach-writable-disk-image"]', {
      what: "Settings Attach Writable Disk Image",
    });
    await focusMacSettings(vmId);
    await waitForFreshDisplayed("#writable-persistence-modal", {
      timeout: 30_000,
      what: "B2 persistence prompt modal",
    });
    await freshClick('#writable-persistence-modal [data-modal="remember"]', {
      what: "Remember for future launches",
    });
    await browser.waitUntil(async () => !(await $("#writable-persistence-modal").isExisting()), {
      timeout: 30_000,
    });
    await settingsDiskPicker.mockRestore();

    const b2Mounted = await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: persistLabel, sessionOnly: false },
      ],
      "Journey B2 initial attach",
    );
    const persistVol = b2Mounted.volumes.find((v) => v.label === persistLabel)!;

    // Write Session 1 marker file through real Settings "Add Files..." coherence window.
    const markerBeforeHash = fileSha256(markerFile);
    await browser.execute(() => {
      const container = document.getElementById("toast-container");
      if (container) container.innerHTML = "";
    });
    const markerPicker = await browser.tauri.mock("plugin:dialog|open");
    await markerPicker.mockResolvedValue([markerFile]);
    const dropBtnSelector = `button[data-action="drop-files-on-volume"][data-volume="${persistVol.path}"]`;
    await waitForFreshEnabled(dropBtnSelector, { timeout: 15_000 });
    await freshClick(dropBtnSelector, { what: "Add Session 1 marker file" });
    await focusMacSettings(vmId);
    let dropToasts: string[] = [];
    let dropError = "";
    await browser.waitUntil(async () => {
      const errEl = await $("#error-modal-message");
      if (await errEl.isExisting()) {
        dropError = (await errEl.getText()).trim();
        return true;
      }
      if (await $("#storage-busy").isExisting()) return false;
      dropToasts = await browser.execute(() =>
        Array.from(document.querySelectorAll("#toast-container .toast__message"))
          .map((el) => el.textContent?.trim() ?? ""),
      );
      return dropToasts.length > 0;
    }, {
      timeout: 60_000,
      interval: 250,
      timeoutMsg: "Add Files did not finish or produce a completion toast",
    });
    await markerPicker.mockRestore();
    if (dropError) {
      throw new Error(`Add Files reported error modal: ${dropError}`);
    }
    expect(dropToasts.join(" | ")).toContain("is on");

    await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: persistLabel, sessionOnly: false },
      ],
      "Journey B2 post-drop remount",
    );
    await browser.saveScreenshot(path.join(artifacts, "b2-remembered-and-dropped.png"));
    await browser.closeWindow();

    await shutDownAndWaitStopped("B2 Shut Down", b1Relaunch.activeLog);

    const afterB2Shutdown = readManifest(library)[0] as {
      writable_volumes: Array<{ label: string; attach_at_start: boolean; session_only?: boolean }>;
    };
    expect(afterB2Shutdown.writable_volumes).toHaveLength(2);
    expect(afterB2Shutdown.writable_volumes.every((v) => v.attach_at_start && !v.session_only)).toBe(true);

    // Relaunch B2 verify: Option 1A + background convergence auto-mounts WorkDisk + PersistDisk + CD!
    const b2Relaunch = await launchAndWaitReady("B2 relaunch", b1Relaunch.activeLog);
    await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: persistLabel, sessionOnly: false },
      ],
      "Journey B2 relaunch convergence",
    );
    await waitForBootCdMounted(b2Relaunch.activeLog, "B2 relaunch");
    await browser.saveScreenshot(path.join(artifacts, "b2-relaunch-all3-mounted.png"));

    // Verify Session 1 file bytes are intact across reboot via Settings "Open on This Computer" + "Put Back".
    await focusMacList();
    await freshClick(`button[data-action="settings"][data-id="${vmId}"]`);
    await focusMacSettings(vmId);
    await freshClick('.console-settings__nav [data-action="switch-section"][data-section="work-disk"]');
    const handOverSelector = `button[data-action="hand-over-volume"][data-volume="${persistVol.path}"]`;
    const putBackSelector = `button[data-action="put-volume-back"][data-volume="${persistVol.path}"]`;
    await waitForFreshEnabled(handOverSelector, { timeout: 20_000 });
    await freshClick(handOverSelector, { what: "Hand over PersistDisk to inspect Session 1 file" });
    await waitForFreshDisplayed("#hand-over-modal", { timeout: 15_000 });
    await freshClick('#hand-over-modal [data-modal="hand-over"]');
    await browser.waitUntil(async () => !(await $("#hand-over-modal").isExisting()), { timeout: 15_000 });
    await waitForFreshEnabled(putBackSelector, { timeout: 60_000 });

    const handoverRoot = path.join(vmDir, "handover");
    const handoverFolders = fs.readdirSync(handoverRoot).filter((n) => !n.startsWith("."));
    expect(handoverFolders).toHaveLength(1);
    const exportedMarker = path.join(handoverRoot, handoverFolders[0], path.basename(markerFile));
    expect(fs.existsSync(exportedMarker)).toBe(true);
    expect(fileSha256(exportedMarker)).toBe(markerBeforeHash);

    await freshClick(putBackSelector, { what: "Put PersistDisk back on Mac" });
    await waitForFreshEnabled(handOverSelector, { timeout: 60_000 });
    await browser.closeWindow();
    await waitForSdl3RunningPanel(vmId);

    await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: persistLabel, sessionOnly: false },
      ],
      "Journey B2 post-put-back",
    );

    // =========================================================================
    // Journey B3: Force Stop prune + pre-launch spawn_vm crash scrub
    // =========================================================================
    await waitForSdl3RunningPanel(vmId);
    const b3Picker = await browser.tauri.mock("plugin:dialog|open");
    await b3Picker.mockResolvedValue(sessionDisk);
    await freshClick('[data-action="device-menu"][data-device="work-disk"]');
    await waitForFreshDisplayed('#context-menu button[data-action="attach-writable-disk-image"]', {
      timeout: 10_000,
    });
    await freshClick('#context-menu button[data-action="attach-writable-disk-image"]');
    await waitForSdl3RunningPanel(vmId);
    await waitForFreshDisplayed("#writable-persistence-modal", { timeout: 30_000 });
    await freshClick('#writable-persistence-modal [data-modal="session"]');
    await browser.waitUntil(async () => !(await $("#writable-persistence-modal").isExisting()), {
      timeout: 30_000,
    });
    await b3Picker.mockRestore();

    await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: persistLabel, sessionOnly: false },
        { label: sessionLabel, sessionOnly: true },
      ],
      "Journey B3 pre-force-stop 3 writable volumes",
    );
    await browser.saveScreenshot(path.join(artifacts, "b3-before-forcestop.png"));

    await forceStopAndWaitStopped("B3 Force Stop");

    const afterForceStop = readManifest(library)[0] as {
      writable_volumes: Array<{ label: string; session_only?: boolean }>;
    };
    expect(afterForceStop.writable_volumes.map((v) => v.label).sort()).toEqual(
      ["WorkDisk", persistLabel].sort(),
    );
    expect(volumesOnDisk(vmDir).some((n) => n.includes("session"))).toBe(false);

    // Simulate an un-reaped SIGKILL crash leftover in manifest + volumes/ and verify spawn_vm scrubs it before launch.
    const crashCopyPath = path.join(vmDir, "volumes", "crashscrub-deadbeef0001.dsk");
    fs.copyFileSync(sessionDisk, crashCopyPath);
    const manifestPath = path.join(library, "vms.json");
    const rawManifest = JSON.parse(fs.readFileSync(manifestPath, "utf8")) as
      | Array<Record<string, unknown>>
      | { profiles: Array<Record<string, unknown>> };
    const rawProfiles = Array.isArray(rawManifest) ? rawManifest : rawManifest.profiles;
    const crashTarget = rawProfiles.find((entry) => entry.id === vmId);
    if (!crashTarget) throw new Error(`Missing profile ${vmId} in manifest for crash simulation`);
    (crashTarget.writable_volumes as Array<Record<string, unknown>>).push({
      path: crashCopyPath,
      kind: "local",
      label: "CrashScrub",
      read_only: false,
      attach_at_start: true,
      bytes: fs.statSync(crashCopyPath).size,
      session_only: true,
    });
    fs.writeFileSync(manifestPath, `${JSON.stringify(rawManifest, null, 2)}\n`);

    const b3Relaunch = await launchAndWaitReady("B3 post-crash relaunch", b2Relaunch.activeLog);
    expect(fs.existsSync(crashCopyPath)).toBe(false);
    const afterCrashScrub = readManifest(library)[0] as {
      writable_volumes: Array<{ label: string; session_only?: boolean }>;
    };
    expect(afterCrashScrub.writable_volumes.map((v) => v.label).sort()).toEqual(
      ["WorkDisk", persistLabel].sort(),
    );

    const b3Mounted = await waitForVolumesMounted(
      [
        { label: "WorkDisk", sessionOnly: false },
        { label: persistLabel, sessionOnly: false },
      ],
      "Journey B3 post-crash clean mount",
    );
    await waitForBootCdMounted(b3Relaunch.activeLog, "B3 relaunch");
    await browser.saveScreenshot(path.join(artifacts, "b3-clean-relaunch.png"));

    await shutDownAndWaitStopped("B3 final clean Shut Down", b3Relaunch.activeLog);

    fs.writeFileSync(
      path.join(artifacts, "media-lifecycle.json"),
      `${JSON.stringify({
        schema: 1,
        vmId,
        b1ArmedAtLaunch: b1Status.armedAtLaunch,
        b1DriverOpen: b1Status.driverOpen,
        b1SessionPrunedOnShutdown: true,
        b2RememberedPersisted: true,
        b2Session1MarkerSha256: markerBeforeHash,
        b3ForceStopPruned: true,
        b3CrashLeftoverScrubbedBySpawnVm: true,
        finalMountedAfterCrashScrub: b3Mounted.volumes.map((v) => ({
          label: v.label,
          mountState: v.mountState,
          drive: v.drive,
          sessionOnly: v.sessionOnly,
        })),
        verdict: "PASS",
      }, null, 2)}\n`,
    );
  });
});
