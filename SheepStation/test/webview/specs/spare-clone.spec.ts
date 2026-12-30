import { expect } from "@wdio/globals";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { captureSdl3FramePixels, inspectRgbaDiversity } from "../console-frame-probe.ts";
import { MAC_ADB_KEYCODES, sendSdl3KeyChord, waitForSdl3RunningPanel } from "../console-transport.ts";
import {
  freshClick,
  freshText,
  freshValue,
  waitForFreshDisplayed,
  waitForFreshEnabled,
} from "../fresh-element.ts";
import { readManifest, type ManifestProfile } from "../library-manifest.ts";
import { defaultProductVmFailures, readVmEvidence } from "../vm-policy.ts";
import { isRunningVmState } from "../vm-row-state.ts";
import { focusMacList, focusMacSettings } from "../workspace.ts";

const POWERDOWN_ACK = /\[(?:CUDA|PMU)\] authentic guest POWERDOWN acknowledged/;
const AF0_CLEAN_VALUES = new Set(["0000", "ffff"]);
const AF0_LIVE_CAP = "[UI-AUTH] AF0-LIVE CAP";
const AF0_LIVE_RE =
  /\[UI-AUTH\] AF0-LIVE (?:HOLD )?[^\n]*?\b(?:from=(?:[0-9a-fA-F]{4}|none)\s+)?(?:to|value)=([0-9a-fA-F]{4})\b/g;
const AF0_BYTES_RE =
  /\[UI-AUTH\] BYTES field=candidate_AF0 address=00000af0 length=2 status=1 domain=\d+ hex=([0-9a-fA-F]{4})\b/g;
const AF0_RECEIPT_RE = /\[POWER-RECEIPT\][^\n]*?\bAF0=([0-9a-fA-F]{4})\b/g;
const DSERR_TAG_RE = /\[DSErr\][^\n]*?\b(?:code|value|to|hex)=(?:0x)?([0-9a-fA-F]{4})\b/gi;

interface SpareCloneManifestEntry extends ManifestProfile {
  name: string;
  disposable?: boolean;
  spare_source_id?: string | null;
  machine_capability?: string | null;
  native_nvram_device?: string | null;
  system_disk?: string | null;
}

interface DSErrSummary {
  status: "clean" | "error" | "unmeasured";
  codes: string[];
  samples: string[];
}

function analyzeDSErr(logText: string): DSErrSummary {
  const samples: string[] = [];
  let capSeen = false;
  let postCapConfirmedZero = false;

  for (const line of logText.split("\n")) {
    if (line.includes(AF0_LIVE_CAP)) capSeen = true;
    for (const pattern of [AF0_LIVE_RE, AF0_BYTES_RE, AF0_RECEIPT_RE, DSERR_TAG_RE]) {
      pattern.lastIndex = 0;
      let match: RegExpExecArray | null;
      while ((match = pattern.exec(line)) !== null) {
        const val = match[1].toLowerCase();
        samples.push(val);
        if (capSeen && pattern === AF0_BYTES_RE && val === "0000") {
          postCapConfirmedZero = true;
        }
      }
    }
  }

  const errorCodes: string[] = [];
  const seenErrors = new Set<string>();
  for (const val of samples) {
    if (!AF0_CLEAN_VALUES.has(val) && !seenErrors.has(val)) {
      seenErrors.add(val);
      errorCodes.push(val);
    }
  }

  if (errorCodes.length > 0) {
    return { status: "error", codes: errorCodes, samples };
  }
  if (samples.length === 0) {
    return { status: "unmeasured", codes: [], samples };
  }
  if (capSeen && !postCapConfirmedZero) {
    return { status: "unmeasured", codes: [], samples };
  }
  if (samples[samples.length - 1] === "0000") {
    return { status: "clean", codes: [], samples };
  }
  return { status: "unmeasured", codes: [], samples };
}

function fileSha256(filePath: string): string {
  const result = spawnSync("shasum", ["-a", "256", filePath], { encoding: "utf8" });
  if (result.status !== 0) {
    throw new Error(`shasum failed on ${filePath}: ${result.stderr}`);
  }
  return result.stdout.trim().split(/\s+/)[0];
}

function managedEmulatorProcesses(vmDir: string): number[] {
  const realVmDir = fs.realpathSync(vmDir);
  const resolvedVmDir = path.resolve(vmDir);
  const slotsRoot = process.env.NS_SLOTS_ROOT ?? "/tmp/ss-slots";
  const homeMarker = `HOME=${realVmDir}`;
  const result = spawnSync("ps", ["-axo", "pid=,ppid=,command="], { encoding: "utf8" });
  if (result.status !== 0) {
    throw new Error(`ps failed while inspecting SheepShaver processes: ${result.stderr}`);
  }
  const table = result.stdout.split("\n").flatMap((line) => {
    const match = line.match(/^\s*(\d+)\s+(\d+)\s+(.*)$/);
    if (!match) return [];
    return [{ pid: Number(match[1]), ppid: Number(match[2]), command: match[3] }];
  });
  const livePids = new Set(table.map((proc) => proc.pid));
  const matches = new Set<number>();
  if (fs.existsSync(slotsRoot)) {
    for (const slot of fs.readdirSync(slotsRoot)) {
      const leasePath = path.join(slotsRoot, slot, "lease");
      if (!fs.existsSync(leasePath)) continue;
      const lease = fs.readFileSync(leasePath, "utf8");
      if (!lease.split("\n").includes("label=siliconsheep") || !lease.includes(homeMarker)) continue;
      const pid = Number(lease.match(/^emu_pid=(\d+)$/m)?.[1]);
      if (Number.isInteger(pid) && pid > 0 && livePids.has(pid)) matches.add(pid);
    }
  }
  const prefsCandidates = [...new Set([
    path.join(realVmDir, "prefs"),
    path.join(resolvedVmDir, "prefs"),
  ])];
  for (const proc of table) {
    const configIdx = proc.command.indexOf(" --config ");
    if (configIdx <= 0) continue;
    const before = proc.command.slice(0, configIdx);
    const firstToken = before.split(/\s+/)[0];
    const isSheepShaver = path.basename(before) === "SheepShaver"
      || path.basename(firstToken) === "SheepShaver";
    if (!isSheepShaver) continue;
    const after = proc.command.slice(configIdx + " --config ".length);
    const ownsPrefs = prefsCandidates.some((prefsPath) =>
      after.startsWith(prefsPath)
      && (after.length === prefsPath.length || /\s/.test(after[prefsPath.length])));
    if (ownsPrefs) matches.add(proc.pid);
  }
  return [...matches].sort((left, right) => left - right);
}

function artifactDir(library: string): string {
  const root = process.env.NS_PHASE_ARTIFACT_ROOT ?? path.join(path.dirname(library), "artifacts");
  fs.mkdirSync(root, { recursive: true });
  return root;
}

function readTypedManifest(library: string): SpareCloneManifestEntry[] {
  return readManifest(library) as SpareCloneManifestEntry[];
}

function readPrefs(library: string, vmId: string): string {
  return fs.readFileSync(path.join(library, vmId, "prefs"), "utf8");
}

function parseVerdictFile(bootLog: string): Record<string, string> | null {
  const verdictPath = path.join(path.dirname(bootLog), "verdict");
  if (!fs.existsSync(verdictPath)) return null;
  const entries = fs.readFileSync(verdictPath, "utf8")
    .split("\n")
    .filter((line) => line.includes("="))
    .map((line) => [line.slice(0, line.indexOf("=")), line.slice(line.indexOf("=") + 1)]);
  return Object.fromEntries(entries);
}

function waitUntilBootReady(
  library: string,
  vmId: string,
  label: string,
  previousLog: string,
  launchedAt: number,
): Promise<{ activeLog: string; logText: string }> {
  const activeLogLink = path.join(library, vmId, "last_run.log");
  let activeLog = "";
  let logText = "";
  return browser.waitUntil(async () => {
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
    timeout: 420_000,
    interval: 500,
    timeoutMsg: `${label} did not reach [READY] desktop settled in boot log`,
  }).then(() => ({ activeLog, logText }));
}

describe("SheepStation live WebView Spare Mac, failed-copy, Duplicate, and Clone & Upgrade (#363)", () => {
  const runLive = process.env.NS_SPARE_CLONE_PHASE === "1" ? it : it.skip;

  let library = "";
  let artifacts = "";
  let originalId = "";
  let originalName = "";
  let originalSystemDisk = "";
  const receipt: Record<string, unknown> = {
    issue: "#363",
    scenarios: {},
  };

  afterEach(async function () {
    if (process.env.NS_SPARE_CLONE_PHASE !== "1" || this.currentTest?.state !== "failed") return;
    if (!artifacts) return;
    const slug = this.currentTest.title.replace(/[^a-z0-9]+/gi, "-");
    for (const capture of [
      async () => fs.writeFileSync(
        path.join(artifacts, `failure-${slug}.html`),
        await browser.execute(() => document.documentElement.outerHTML),
      ),
      async () => browser.saveScreenshot(path.join(artifacts, `failure-${slug}.png`)),
    ]) {
      try { await capture(); } catch (err) { console.warn("Failure capture:", err); }
    }
  });

  before(async function () {
    if (process.env.NS_SPARE_CLONE_PHASE !== "1") return;
    library = fs.realpathSync(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    artifacts = artifactDir(library);

    await browser.tauri.switchWindow("main");
    await browser.waitUntil(async () => (await $("#app").getHTML()).length > 200, {
      timeout: 20_000,
      timeoutMsg: "Frontend never rendered",
    });
    await waitForFreshDisplayed(".vm-row", {
      timeout: 15_000,
      timeoutMsg: "Isolated library rendered no Mac rows",
    });

    const manifest = readTypedManifest(library);
    expect(manifest).toHaveLength(1);
    const original = manifest[0];
    originalId = original.id;
    originalName = original.name;
    originalSystemDisk = original.system_disk ?? path.join(library, originalId, "system.dsk");
    expect(fs.existsSync(originalSystemDisk)).toBe(true);
    expect(original.machine_capability ?? null).toBeNull();
    expect(original.disposable ?? false).toBe(false);

    receipt.library = library;
    receipt.original = {
      id: originalId,
      name: originalName,
      systemDisk: originalSystemDisk,
      initialSha256: fileSha256(originalSystemDisk),
    };
  });

  after(() => {
    if (process.env.NS_SPARE_CLONE_PHASE !== "1" || !artifacts) return;
    fs.writeFileSync(
      path.join(artifacts, "spare-clone-receipt.json"),
      `${JSON.stringify(receipt, null, 2)}\n`,
    );
  });

  async function launchAndVerifyReady(vmId: string, label: string) {
    const activeLogLink = path.join(library, vmId, "last_run.log");
    const previousLog = (() => {
      try { return fs.realpathSync(activeLogLink); } catch { return ""; }
    })();
    const launchedAt = Date.now();

    await focusMacList();
    await freshClick(`.vm-row[data-id="${vmId}"]`, { what: `select ${label}` });
    await waitForFreshEnabled(`.detail-header button[data-action="launch"][data-id="${vmId}"]`, {
      what: `${label} Start Up button`,
    });
    await freshClick(`.detail-header button[data-action="launch"][data-id="${vmId}"]`, {
      what: `${label} Start Up button`,
    });
    expect(await $("#graphics-start-modal").isExisting()).toBe(false);

    await browser.waitUntil(async () => {
      try {
        const text = await $(`.vm-row[data-id="${vmId}"] .vm-row__state`).getText();
        return isRunningVmState(text);
      } catch {
        return false;
      }
    }, {
      timeout: 30_000,
      timeoutMsg: `${label} did not enter Running state`,
    });

    const { activeLog, logText } = await waitUntilBootReady(library, vmId, label, previousLog, launchedAt);
    expect(logText).toContain("family=v02.28");
    expect(logText).toContain("[SYSV] osVersion=0x0922");
    expect(defaultProductVmFailures(logText)).toEqual([]);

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
      timeoutMsg: `${label} SDL3 framebuffer did not show live pixels`,
    });

    return { activeLog, logText };
  }

  async function shutDownAndVerifyClean(vmId: string, label: string, activeLog: string) {
    await focusMacList();
    await freshClick(`.vm-row[data-id="${vmId}"]`, { what: `select ${label} for shutdown` });
    await waitForFreshDisplayed(`.detail-header button[data-action="console-power"][data-id="${vmId}"]`, {
      what: `${label} Power button`,
    });
    await freshClick(`.detail-header button[data-action="console-power"][data-id="${vmId}"]`, {
      what: `${label} Power button`,
    });
    await waitForFreshDisplayed("#console-power-modal", {
      timeout: 10_000,
      timeoutMsg: `${label} Power modal did not appear`,
    });
    await freshClick('#console-power-modal button[data-power-decision="shutdown"]', {
      what: `${label} Shut Down choice`,
    });
    await browser.waitUntil(async () => !(await $("#console-power-modal").isExisting()), {
      timeout: 10_000,
      timeoutMsg: `${label} Power modal stayed open`,
    });

    await browser.waitUntil(async () => {
      try {
        return (await $(`.vm-row[data-id="${vmId}"] .vm-row__state`).getText()) === "Stopped";
      } catch {
        return false;
      }
    }, {
      timeout: 120_000,
      interval: 250,
      timeoutMsg: `${label} did not return to Stopped state after Shut Down`,
    });

    let finalLog = "";
    let verdict: Record<string, string> | null = null;
    await browser.waitUntil(async () => {
      if (!fs.existsSync(activeLog)) return false;
      finalLog = fs.readFileSync(activeLog, "utf8");
      verdict = parseVerdictFile(activeLog);
      const exitedZero = verdict ? verdict.exit === "0" : managedEmulatorProcesses(path.join(library, vmId)).length === 0;
      return POWERDOWN_ACK.test(finalLog) && exitedZero;
    }, {
      timeout: 20_000,
      interval: 250,
      timeoutMsg: `${label} did not record authentic POWERDOWN and exit=0`,
    });

    expect(defaultProductVmFailures(finalLog)).toEqual([]);
    const dserr = analyzeDSErr(finalLog);
    expect(dserr.status).toBe("clean");
    expect(dserr.codes).toEqual([]);
    const vmState = readVmEvidence(finalLog);
    const capabilityLine = finalLog.split("\n").find((line) => line.startsWith("[MACHINE-CAPABILITY]")) ?? "";
    return {
      activeLog,
      finalLog,
      dserr,
      vmState,
      capabilityLine,
      verdict,
      shutdown: "POWERDOWN",
      bootLogArchivedName: path.basename(activeLog),
    };
  }

  async function deleteMacViaUi(vmId: string, label: string) {
    await focusMacList();
    await freshClick(`.vm-row[data-id="${vmId}"]`, { what: `select ${label} to delete` });
    await freshClick(`button[data-action="vm-actions"][data-id="${vmId}"]`, {
      what: `${label} Actions menu`,
    });
    await freshClick(`#context-menu button[data-action="delete"][data-id="${vmId}"]`, {
      what: `${label} Delete item`,
    });
    await waitForFreshDisplayed("#delete-mac-confirm", {
      timeout: 10_000,
      timeoutMsg: `${label} delete confirmation did not open`,
    });
    await freshClick('#delete-mac-confirm [data-modal="confirm"]', {
      what: `${label} confirm delete`,
    });
    await browser.waitUntil(async () => !(await $("#delete-mac-confirm").isExisting()), {
      timeout: 10_000,
      timeoutMsg: `${label} delete modal did not close`,
    });
    await browser.waitUntil(async () => !(await $(`.vm-row[data-id="${vmId}"]`).isExisting()), {
      timeout: 20_000,
      timeoutMsg: `${label} did not leave the Library list`,
    });
  }

  function retainLogCopy(srcLog: string, destName: string): string {
    const dest = path.join(artifacts, destName);
    fs.copyFileSync(srcLog, dest);
    return dest;
  }

  runLive("induces clone and spare copy failures cleanly with UI error modal and atomic cleanup", async () => {
    const beforeSha = fileSha256(originalSystemDisk);
    const probeDir = path.join(library, originalId, "unreadable-copy-probe");
    fs.mkdirSync(probeDir, { recursive: true });
    fs.chmodSync(probeDir, 0o000);

    const errors: Array<{ action: string; message: string; entriesAfter: string[] }> = [];
    try {
      for (const [action, expectedPrefix] of [
        ["duplicate", "Failed to duplicate:"],
        ["create-spare", "Could not create Spare Mac:"],
      ] as const) {
        await focusMacList();
        await freshClick(`.vm-row[data-id="${originalId}"]`, { what: `select original before failed ${action}` });
        await freshClick(`button[data-action="vm-actions"][data-id="${originalId}"]`, {
          what: `Actions menu for failed ${action}`,
        });
        await freshClick(`#context-menu button[data-action="${action}"][data-id="${originalId}"]`, {
          what: `trigger failed ${action}`,
        });
        await waitForFreshDisplayed("#error-modal", {
          timeout: 15_000,
          timeoutMsg: `Failed ${action} did not display #error-modal`,
        });
        const msg = await freshText("#error-modal-message");
        expect(msg).toContain(expectedPrefix);
        if (action === "duplicate") {
          await browser.saveScreenshot(path.join(artifacts, "01-failed-copy-error-modal.png"));
        }
        await freshClick('#error-modal [data-modal="cancel"]', {
          what: `dismiss ${action} error modal`,
        });
        await browser.waitUntil(async () => !(await $("#error-modal").isExisting()), {
          timeout: 10_000,
          timeoutMsg: `#error-modal did not close after ${action}`,
        });

        const entriesAfter = fs.readdirSync(library).sort();
        const nonHidden = entriesAfter.filter((name) => !name.startsWith("."));
        const unexpectedHidden = entriesAfter.filter(
          (name) =>
            name.startsWith(".") &&
            ![".library-commit.lock", ".manifest-originals", ".manifest-transactions"].includes(name),
        );
        expect(nonHidden).toEqual([originalId, "vms.json"].sort());
        expect(unexpectedHidden).toEqual([]);
        expect(readTypedManifest(library)).toHaveLength(1);
        expect(fileSha256(originalSystemDisk)).toBe(beforeSha);
        errors.push({ action, message: msg, entriesAfter });
      }
    } finally {
      try { fs.chmodSync(probeDir, 0o755); } catch { /* ignore */ }
      fs.rmSync(probeDir, { recursive: true, force: true });
    }

    (receipt.scenarios as Record<string, unknown>).failedCopy = {
      status: "PASS",
      errors,
      originalDiskSha256Unchanged: true,
    };
  });

  runLive("duplicates a stopped 9.2.2 Mac in WebView, boots with v02.28/VM-on/clean DSErr/POWERDOWN, and leaves original untouched", async () => {
    const origShaBefore = fileSha256(originalSystemDisk);
    const knownIds = new Set(readTypedManifest(library).map((entry) => entry.id));
    await focusMacList();
    await freshClick(`.vm-row[data-id="${originalId}"]`, { what: "select original for Duplicate" });
    await freshClick(`button[data-action="vm-actions"][data-id="${originalId}"]`, { what: "Actions for Duplicate" });
    await freshClick(`#context-menu button[data-action="duplicate"][data-id="${originalId}"]`, { what: "Duplicate menu item" });

    let duplicate!: SpareCloneManifestEntry;
    await browser.waitUntil(async () => {
      const m = readTypedManifest(library);
      const cand = m.find((entry) => !knownIds.has(entry.id));
      if (!cand) return false;
      duplicate = cand;
      return await $(`.vm-row[data-id="${cand.id}"]`).isExisting();
    }, {
      timeout: 60_000,
      interval: 250,
      timeoutMsg: "Duplicate did not appear in Library and vms.json",
    });

    const original = readTypedManifest(library).find((entry) => entry.id === originalId)!;
    expect(duplicate.name).toBe(`${originalName} (Copy)`);
    expect(duplicate.disposable ?? false).toBe(false);
    expect(duplicate.machine_capability ?? null).toBeNull();
    expect(duplicate.native_nvram_device).toBeTruthy();
    expect(duplicate.native_nvram_device).not.toBe(original.native_nvram_device);
    expect(duplicate.system_disk).toBe(path.join(library, duplicate.id, "system.dsk"));
    const dupPrefs = readPrefs(library, duplicate.id);
    expect(dupPrefs).not.toMatch(/^nonet true$/m);

    await browser.saveScreenshot(path.join(artifacts, "02-duplicate-selected.png"));
    const boot = await launchAndVerifyReady(duplicate.id, "Duplicate Mac");
    const done = await shutDownAndVerifyClean(duplicate.id, "Duplicate Mac", boot.activeLog);
    expect(done.capabilityLine).toContain("capability=faithful");
    const archivedLog = retainLogCopy(done.activeLog, "duplicate-boot.log");
    fs.writeFileSync(
      path.join(artifacts, "vms-after-duplicate.json"),
      fs.readFileSync(path.join(library, "vms.json")),
    );

    const origShaAfter = fileSha256(originalSystemDisk);
    expect(origShaAfter).toBe(origShaBefore);

    await deleteMacViaUi(duplicate.id, "Duplicate Mac");

    (receipt.scenarios as Record<string, unknown>).duplicateParityBoot = {
      status: "PASS",
      duplicateId: duplicate.id,
      duplicateName: duplicate.name,
      nativeNvramDevice: duplicate.native_nvram_device,
      originalNativeNvramDevice: original.native_nvram_device,
      capabilityLine: done.capabilityLine,
      dserr: done.dserr,
      shutdown: done.shutdown,
      vmState: done.vmState,
      verdict: done.verdict,
      bootLog: archivedLog,
      originalDiskSha256Before: origShaBefore,
      originalDiskSha256After: origShaAfter,
      originalUntouched: true,
    };
  });

  runLive("runs Clone & Upgrade to OS 9.3 end-to-end, verifies enhanced capability, and boots cleanly", async () => {
    const origShaBefore = fileSha256(originalSystemDisk);
    const knownIds = new Set(readTypedManifest(library).map((entry) => entry.id));
    await focusMacList();
    await freshClick(`.vm-row[data-id="${originalId}"]`, { what: "select original for Clone & Upgrade" });
    await freshClick(`button[data-action="vm-actions"][data-id="${originalId}"]`, { what: "Actions for Clone & Upgrade" });
    await waitForFreshEnabled(`#context-menu button[data-action="clone-and-upgrade"][data-id="${originalId}"]`, {
      what: "Clone & Upgrade to OS 9.3 menu item",
    });
    await freshClick(`#context-menu button[data-action="clone-and-upgrade"][data-id="${originalId}"]`, {
      what: "Clone & Upgrade to OS 9.3 menu item",
    });
    await waitForFreshDisplayed("#clone-and-upgrade-confirm", {
      timeout: 10_000,
      timeoutMsg: "#clone-and-upgrade-confirm modal did not appear",
    });
    await browser.saveScreenshot(path.join(artifacts, "03-clone-upgrade-confirm.png"));
    await freshClick('#clone-and-upgrade-confirm [data-modal="confirm"]', {
      what: "confirm Clone & Upgrade",
    });
    await browser.waitUntil(async () => !(await $("#clone-and-upgrade-confirm").isExisting()), {
      timeout: 10_000,
      timeoutMsg: "#clone-and-upgrade-confirm did not close",
    });

    let upgraded!: SpareCloneManifestEntry;
    await browser.waitUntil(async () => {
      const m = readTypedManifest(library);
      const cand = m.find((entry) => !knownIds.has(entry.id));
      if (!cand) return false;
      upgraded = cand;
      return await $(`.vm-row[data-id="${cand.id}"]`).isExisting();
    }, {
      timeout: 60_000,
      interval: 250,
      timeoutMsg: "Clone & Upgrade Mac did not appear in Library and vms.json",
    });

    const originalAfterClone = readTypedManifest(library).find((entry) => entry.id === originalId)!;
    expect(upgraded.name).toBe(`${originalName} (OS 9.3)`);
    expect(upgraded.machine_capability).toBe("enhanced");
    expect(originalAfterClone.machine_capability ?? null).toBeNull();
    expect(upgraded.native_nvram_device).toBeTruthy();
    expect(upgraded.native_nvram_device).not.toBe(originalAfterClone.native_nvram_device);

    const upgradedPrefs = readPrefs(library, upgraded.id);
    const originalPrefs = readPrefs(library, originalId);
    expect(upgradedPrefs).toMatch(/^machine_capability enhanced$/m);
    expect(originalPrefs).not.toMatch(/^machine_capability enhanced$/m);
    expect(fileSha256(originalSystemDisk)).toBe(origShaBefore);

    // Verify Settings shows enhanced capability profile on the upgraded clone.
    await freshClick(`.vm-row[data-id="${upgraded.id}"]`, { what: "select upgraded clone" });
    await freshClick(`.detail-header button[data-action="settings"][data-id="${upgraded.id}"]`, {
      what: "open Mac Settings on upgraded clone",
    });
    await focusMacSettings(upgraded.id);
    await freshClick('.console-settings__tab[data-section="compatibility"]', {
      what: "ROM & Compatibility settings tab",
    });
    await waitForFreshDisplayed("#setting-machine-capability", {
      timeout: 15_000,
      timeoutMsg: "Capability profile selector did not render in Settings",
    });
    expect(await freshValue("#setting-machine-capability")).toBe("enhanced");
    await waitForFreshDisplayed("[data-enhanced-capability-options]", {
      timeout: 10_000,
      timeoutMsg: "Enhanced capability callout did not render",
    });
    await browser.saveScreenshot(path.join(artifacts, "04-upgraded-settings-capability.png"));
    await freshClick('[data-action="back-to-library"]', { what: "return to Library from Settings" });
    const settingsLabel = `configuration-${upgraded.id.replace(/[^a-zA-Z0-9_-]/g, "-")}`;
    await browser.switchToWindow("main");
    await browser.waitUntil(async () => !(await browser.execute(async (label: string) => {
      const api = (window as unknown as {
        __TAURI_INTERNALS__: { invoke: (command: string) => Promise<string[]> };
      }).__TAURI_INTERNALS__;
      return (await api.invoke("plugin:window|get_all_windows")).includes(label);
    }, settingsLabel)), {
      timeout: 10_000,
      timeoutMsg: "Settings window did not close on Done",
    });
    await focusMacList();

    fs.writeFileSync(
      path.join(artifacts, "vms-after-clone-upgrade.json"),
      fs.readFileSync(path.join(library, "vms.json")),
    );

    const boot = await launchAndVerifyReady(upgraded.id, "Clone & Upgrade OS 9.3 Mac");
    const done = await shutDownAndVerifyClean(upgraded.id, "Clone & Upgrade OS 9.3 Mac", boot.activeLog);
    expect(done.capabilityLine).toContain("capability=enhanced");
    const archivedLog = retainLogCopy(done.activeLog, "clone-upgrade-boot.log");

    const origShaAfter = fileSha256(originalSystemDisk);
    expect(origShaAfter).toBe(origShaBefore);

    await deleteMacViaUi(upgraded.id, "Clone & Upgrade OS 9.3 Mac");

    (receipt.scenarios as Record<string, unknown>).cloneAndUpgrade = {
      status: "PASS",
      upgradedId: upgraded.id,
      upgradedName: upgraded.name,
      manifestCapability: upgraded.machine_capability,
      originalManifestCapability: originalAfterClone.machine_capability ?? null,
      prefsHasEnhanced: true,
      capabilityLine: done.capabilityLine,
      dserr: done.dserr,
      shutdown: done.shutdown,
      vmState: done.vmState,
      verdict: done.verdict,
      bootLog: archivedLog,
      originalDiskSha256Before: origShaBefore,
      originalDiskSha256After: origShaAfter,
      originalUntouched: true,
    };
  });

  runLive("runs Spare Mac and original simultaneously with isolated edits, then verifies Discard Spare Mac Cancel and Confirm", async () => {
    const origShaBefore = fileSha256(originalSystemDisk);
    const knownIds = new Set(readTypedManifest(library).map((entry) => entry.id));

    await focusMacList();
    await freshClick(`.vm-row[data-id="${originalId}"]`, { what: "select original for Spare Mac" });
    await freshClick(`button[data-action="vm-actions"][data-id="${originalId}"]`, { what: "Actions for New Spare Mac" });
    await freshClick(`#context-menu button[data-action="create-spare"][data-id="${originalId}"]`, {
      what: "New Spare Mac menu item",
    });

    let spare!: SpareCloneManifestEntry;
    await browser.waitUntil(async () => {
      const m = readTypedManifest(library);
      const cand = m.find((entry) => !knownIds.has(entry.id));
      if (!cand) return false;
      spare = cand;
      return await $(`.vm-row[data-id="${cand.id}"]`).isExisting();
    }, {
      timeout: 60_000,
      interval: 250,
      timeoutMsg: "Spare Mac did not appear in Library and vms.json",
    });

    expect(spare.disposable).toBe(true);
    expect(spare.spare_source_id).toBe(originalId);
    const spareSystemDisk = spare.system_disk ?? path.join(library, spare.id, "system.dsk");
    expect(spareSystemDisk).toBe(path.join(library, spare.id, "system.dsk"));
    const spareShaBeforeBoot = fileSha256(spareSystemDisk);

    const sparePrefs = readPrefs(library, spare.id);
    for (const isolatedPref of [
      "nonet true",
      "noclipboard true",
      "extfs false",
      "hybrid false",
      "webview false",
      "seamless false",
      "printer off",
      "seriala /dev/null",
      "serialb /dev/null",
    ]) {
      expect(sparePrefs).toContain(isolatedPref);
    }

    await waitForFreshDisplayed('[data-spare-mac-notice] [data-action="discard-spare"]', {
      timeout: 10_000,
      timeoutMsg: "Spare Mac banner and Discard Spare Mac button did not appear",
    });
    await browser.saveScreenshot(path.join(artifacts, "05-spare-mac-detail.png"));
    fs.writeFileSync(
      path.join(artifacts, "vms-with-spare.json"),
      fs.readFileSync(path.join(library, "vms.json")),
    );

    // 1) Boot Spare Mac and mutate its state while Original stays stopped.
    const spareBoot = await launchAndVerifyReady(spare.id, "Spare Mac");
    // Finder Cmd+N (ADB command + 0x2d) creates a new folder on the Spare desktop.
    await sendSdl3KeyChord(spare.id, [MAC_ADB_KEYCODES.command, 0x2d]);
    await browser.pause(2_000);
    const origShaWhileSpareBootedAndEdited = fileSha256(originalSystemDisk);
    expect(origShaWhileSpareBootedAndEdited).toBe(origShaBefore);

    // 2) Boot Original while Spare Mac is still running so both run simultaneously.
    const origBoot = await launchAndVerifyReady(originalId, "Original Mac (simultaneous)");
    await browser.waitUntil(async () => {
      const sState = await $(`.vm-row[data-id="${spare.id}"] .vm-row__state`).getText();
      const oState = await $(`.vm-row[data-id="${originalId}"] .vm-row__state`).getText();
      return isRunningVmState(sState) && isRunningVmState(oState);
    }, {
      timeout: 15_000,
      timeoutMsg: "Both Spare Mac and Original Mac were not Running simultaneously",
    });

    const sparePids = managedEmulatorProcesses(path.join(library, spare.id));
    const origPids = managedEmulatorProcesses(path.join(library, originalId));
    expect(sparePids).toHaveLength(1);
    expect(origPids).toHaveLength(1);
    expect(sparePids[0]).not.toBe(origPids[0]);

    const spareSock = fs.readFileSync(path.join(library, spare.id, "rpc_socket"), "utf8").trim();
    const origSock = fs.readFileSync(path.join(library, originalId, "rpc_socket"), "utf8").trim();
    expect(spareSock).not.toBe(origSock);

    await browser.saveScreenshot(path.join(artifacts, "06-dual-mac-simultaneous.png"));

    // Perform another Finder Cmd+N on Spare while Original is running simultaneously.
    await sendSdl3KeyChord(spare.id, [MAC_ADB_KEYCODES.command, 0x2d]);
    await browser.pause(1_500);

    // Shut down Spare Mac cleanly first, then Original Mac cleanly.
    const spareDone = await shutDownAndVerifyClean(spare.id, "Spare Mac", spareBoot.activeLog);
    const spareLogCopy = retainLogCopy(spareDone.activeLog, "spare-boot.log");
    const spareShaAfterBoot = fileSha256(spareSystemDisk);
    expect(spareShaAfterBoot).not.toBe(spareShaBeforeBoot);

    const origDone = await shutDownAndVerifyClean(originalId, "Original Mac (simultaneous)", origBoot.activeLog);
    const origLogCopy = retainLogCopy(origDone.activeLog, "original-simultaneous-boot.log");
    const origShaAfterDualShutdown = fileSha256(originalSystemDisk);

    // 3) Interactive Discard Spare Mac...: Cancel preserves Spare Mac intact, Confirm removes it cleanly.
    await focusMacList();
    await freshClick(`.vm-row[data-id="${spare.id}"]`, { what: "select Spare Mac for Discard Cancel test" });
    await waitForFreshDisplayed(`[data-spare-mac-notice] button[data-action="discard-spare"][data-id="${spare.id}"]`, {
      timeout: 10_000,
      timeoutMsg: "Discard Spare Mac button not shown on Spare Mac",
    });
    await freshClick(`[data-spare-mac-notice] button[data-action="discard-spare"][data-id="${spare.id}"]`, {
      what: "Discard Spare Mac button (Cancel test)",
    });
    await waitForFreshDisplayed("#discard-spare-mac-confirm", {
      timeout: 10_000,
      timeoutMsg: "#discard-spare-mac-confirm did not open on changed Spare Mac",
    });
    await browser.saveScreenshot(path.join(artifacts, "07-discard-spare-confirm.png"));
    await freshClick('#discard-spare-mac-confirm [data-modal="cancel"]', {
      what: "Cancel Discard Spare Mac",
    });
    await browser.waitUntil(async () => !(await $("#discard-spare-mac-confirm").isExisting()), {
      timeout: 10_000,
      timeoutMsg: "#discard-spare-mac-confirm stayed open after Cancel",
    });

    // Spare Mac must still exist intact in UI, manifest, and filesystem.
    expect(await $(`.vm-row[data-id="${spare.id}"]`).isExisting()).toBe(true);
    expect(readTypedManifest(library).some((entry) => entry.id === spare.id)).toBe(true);
    expect(fs.existsSync(spareSystemDisk)).toBe(true);
    expect(fileSha256(spareSystemDisk)).toBe(spareShaAfterBoot);

    // Now discard via Actions menu -> Discard Spare Mac… and Confirm.
    await freshClick(`button[data-action="vm-actions"][data-id="${spare.id}"]`, {
      what: "Actions menu on Spare Mac for Confirm discard",
    });
    const discardMenuItem = await $(`#context-menu button[data-action="delete"][data-id="${spare.id}"]`).getText();
    expect(discardMenuItem).toContain("Discard Spare Mac");
    await freshClick(`#context-menu button[data-action="delete"][data-id="${spare.id}"]`, {
      what: "Discard Spare Mac menu item",
    });
    await waitForFreshDisplayed("#discard-spare-mac-confirm", {
      timeout: 10_000,
      timeoutMsg: "#discard-spare-mac-confirm did not open from Actions menu",
    });
    await freshClick('#discard-spare-mac-confirm [data-modal="confirm"]', {
      what: "Confirm Discard Spare Mac",
    });
    await browser.waitUntil(async () => !(await $("#discard-spare-mac-confirm").isExisting()), {
      timeout: 10_000,
      timeoutMsg: "#discard-spare-mac-confirm stayed open after Confirm",
    });

    await browser.waitUntil(async () => {
      const m = readTypedManifest(library);
      return m.length === 1 && m[0].id === originalId && !(await $(`.vm-row[data-id="${spare.id}"]`).isExisting());
    }, {
      timeout: 30_000,
      interval: 250,
      timeoutMsg: "Confirmed Discard Spare Mac did not remove Spare Mac",
    });
    expect(fs.existsSync(path.join(library, spare.id))).toBe(false);
    expect(fs.existsSync(originalSystemDisk)).toBe(true);
    expect(fileSha256(originalSystemDisk)).toBe(origShaAfterDualShutdown);

    (receipt.scenarios as Record<string, unknown>).spareAndDualMac = {
      status: "PASS",
      spareId: spare.id,
      spareName: spare.name,
      sparePids,
      origPids,
      spareDiskSha256BeforeBoot: spareShaBeforeBoot,
      spareDiskSha256AfterBoot: spareShaAfterBoot,
      spareDiskMutated: spareShaAfterBoot !== spareShaBeforeBoot,
      originalDiskSha256BeforeSpare: origShaBefore,
      originalDiskSha256WhileSpareEdited: origShaWhileSpareBootedAndEdited,
      originalUntouchedDuringSpareEdit: true,
      originalDiskSha256AfterDualShutdown: origShaAfterDualShutdown,
      originalDiskSha256AfterSpareDiscard: fileSha256(originalSystemDisk),
      discardCancelPreservedSpare: true,
      discardConfirmRemovedBundle: true,
      spareShutdown: spareDone.shutdown,
      spareDserr: spareDone.dserr,
      spareVmState: spareDone.vmState,
      spareVerdict: spareDone.verdict,
      spareBootLog: spareLogCopy,
      originalShutdown: origDone.shutdown,
      originalDserr: origDone.dserr,
      originalVmState: origDone.vmState,
      originalVerdict: origDone.verdict,
      originalBootLog: origLogCopy,
    };
  });
});
