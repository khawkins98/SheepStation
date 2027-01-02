import { collectSystemIdleSample } from "../console-activity-sample.ts";
import {
  captureSdl3FramePixels,
  inspectRgbaDiversity,
  rgbaColorDominance,
  rgbaRegionRms,
  rgbaSampleDifference,
  rgbaSampleRestoration,
  rgbaSignatureHex,
} from "../console-frame-probe.ts";
import {
  MAC_ADB_KEYCODES,
  emitSdl3ResizeRequested,
  readSdl3Stats,
  requestSdl3CloseModal,
  requestedConsoleTransport,
  runHostMenuCheck,
  sdl3WindowFrame,
  sendSdl3Button,
  sendSdl3Key,
  sendSdl3KeyChord,
  sendSdl3Pointer,
  setSdl3WindowFrame,
  translatedKeyWasPairedForTransport,
  typeSdl3Text,
  waitForSdl3RunningPanel,
} from "../console-transport.ts";
import { recordConsoleHarnessRefusal } from "../console-harness-refusal.ts";
import { openAssistant, selectAssistantTarget, waitForAssistantClosed, focusMacSettings, focusMacList, focusLibraryRunningPanel } from "../workspace.ts";
import { expect } from "@wdio/globals";
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { randomUUID } from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { readManifest } from "../library-manifest.ts";
import { RUNNING_VM_STATE, isRunningVmState } from "../vm-row-state.ts";
import { titleFromFileName, volumeNameFor } from "../../../src/shared/disc-titles.ts";
import { checkUnclassicDisks, readExactManagedLog, unclassicRuntimeDir } from "../managed-run.ts";
import { manualResizeSize, offeredManualResizeChoice } from "../manual-resize-choice.ts";
import { nativeGoldenGuest } from "../native-guest-contract.ts";
import { nativeServiceWitness } from "../native-nvram-witness.ts";
import { defaultProductVmFailures } from "../vm-policy.ts";
import {
  type FinderTarget, finderContext, guardedFinderOpen, qualifiedFinderOwnsGuest, qualifiedOwner, waitForGuestUiSnapshot,
} from "../guest-ui-snapshot.ts";
import {
  freshAttr, freshClick, freshEnabled, freshSelected, freshSetValue, freshText, freshValue,
  waitForFreshDisabled, waitForFreshDisplayed, waitForFreshEnabled,
} from "../fresh-element.ts";

// The engine tags power receipts with the power controller: Cuda on desktop Macs, PMU on the
// PowerBook profile (#37), which the app picks by default on a battery-powered host.
const POWERDOWN_ACK = /\[(?:CUDA|PMU)\] authentic guest POWERDOWN acknowledged/;

// Toasts last 5 s (shared/toast.ts) and a spec may be busy elsewhere for longer than that, so a
// one-shot read of #toast-container can miss a toast the product really showed (#3686). Latch
// every toast text the CURRENT window's document renders from now on. Per document: call it in
// the window whose code will show the toast. It records text only; it does not prove which action
// produced a toast, so callers match the exact product wording.
async function latchToasts(): Promise<void> {
  await browser.execute(() => {
    const w = window as typeof window & { __nsToastLatch?: string[]; __nsToastObserver?: MutationObserver };
    w.__nsToastLatch = [];
    w.__nsToastObserver?.disconnect();
    const record = () => {
      for (const node of document.querySelectorAll("#toast-container .toast")) {
        const text = node.textContent || "";
        if (text && !w.__nsToastLatch!.includes(text)) w.__nsToastLatch!.push(text);
      }
    };
    w.__nsToastObserver = new MutationObserver(record);
    w.__nsToastObserver.observe(document.body, { childList: true, subtree: true, characterData: true });
    record();
  });
}

async function latchedToasts(): Promise<string> {
  return browser.execute(() =>
    ((window as typeof window & { __nsToastLatch?: string[] }).__nsToastLatch ?? []).join("\n"));
}

function mergeConsoleOpticalEvidence(artifacts: string, fields: Record<string, unknown>): void {
  const evidencePath = path.join(artifacts, "console-optical.json");
  const existing = JSON.parse(fs.readFileSync(evidencePath, "utf8")) as Record<string, unknown>;
  fs.writeFileSync(evidencePath, `${JSON.stringify({ ...existing, ...fields }, null, 2)}\n`);
}

async function latchedToastLines(): Promise<string[]> {
  return (await latchedToasts()).split("\n").map((line) => line.trim()).filter(Boolean);
}

// Preserve the configured hardware arm while accepting a fresh Start. Decide
// whether the question is expected from the exact selected profile, rather than
// racing an asynchronous modal against an unrelated row's Running label.
async function acceptStartupGraphics(): Promise<void> {
  // The pre-start graphics chooser modal is retired; verify it does not appear.
  expect(await $("#graphics-start-modal").isExisting()).toBe(false);
}

// Lifecycle and interaction can run against the same installed library in separate
// evidence packets. Honor the phase override for both so one continuation cannot
// overwrite the preceding run's screenshots. Without an override, retain the
// library-parent default; this chooses a destination, not a unique run identity.
function phaseArtifactRoot(library: string): string {
  return process.env.NS_PHASE_ARTIFACT_ROOT ?? path.join(path.dirname(library), "artifacts");
}

interface ProcessSample {
  pid: number;
  ppid: number;
  cpuSeconds: number;
  command: string;
}

function parseProcessCpuTime(value: string): number {
  const dayParts = value.split("-");
  const daySeconds = dayParts.length === 2 ? Number(dayParts[0]) * 86_400 : 0;
  const clock = dayParts[dayParts.length - 1].split(":").map(Number);
  if (clock.some((part) => !Number.isFinite(part))) return 0;
  if (clock.length === 3) return daySeconds + clock[0] * 3_600 + clock[1] * 60 + clock[2];
  if (clock.length === 2) return daySeconds + clock[0] * 60 + clock[1];
  return daySeconds + (clock[0] ?? 0);
}

function processTable(): ProcessSample[] {
  const result = spawnSync("ps", ["-axo", "pid=,ppid=,time=,command="], { encoding: "utf8" });
  if (result.status !== 0) throw new Error(`ps failed while sampling Console CPU: ${result.stderr}`);
  return result.stdout.split("\n").flatMap((line) => {
    const match = line.match(/^\s*(\d+)\s+(\d+)\s+(\S+)\s+(.*)$/);
    if (!match) return [];
    return [{
      pid: Number(match[1]),
      ppid: Number(match[2]),
      cpuSeconds: parseProcessCpuTime(match[3]),
      command: match[4],
    }];
  });
}

function processTreeCpuSeconds(rootPid: number, table: ProcessSample[]): { cpuSeconds: number; pids: number[] } {
  const owned = new Set([rootPid]);
  let changed = true;
  while (changed) {
    changed = false;
    for (const process of table) {
      if (owned.has(process.ppid) && !owned.has(process.pid)) {
        owned.add(process.pid);
        changed = true;
      }
    }
  }
  return {
    cpuSeconds: table.filter((process) => owned.has(process.pid))
      .reduce((total, process) => total + process.cpuSeconds, 0),
    pids: [...owned].sort((left, right) => left - right),
  };
}

function managedEmulatorProcesses(vmDir: string): number[] {
  const realVmDir = fs.realpathSync(vmDir);
  const resolvedVmDir = path.resolve(vmDir);
  const slotsRoot = process.env.NS_SLOTS_ROOT ?? "/tmp/ss-slots";
  // macOS canonicalizes /tmp to /private/tmp before the launcher writes the
  // authoritative lease, while WebDriver retains the spelling it was given.
  // Compare real paths so a harmless alias cannot make us sample another VM.
  const homeMarker = `HOME=${realVmDir}`;
  const table = processTable();
  const livePids = new Set(table.map((process) => process.pid));
  const matches = new Set<number>();
  if (fs.existsSync(slotsRoot)) {
    for (const slot of fs.readdirSync(slotsRoot)) {
      const leasePath = path.join(slotsRoot, slot, "lease");
      if (!fs.existsSync(leasePath)) continue;
      const lease = fs.readFileSync(leasePath, "utf8");
      if (!lease.split("\n").includes("label=siliconsheep") || !lease.includes(homeMarker)) continue;
      const pid = Number(lease.match(/^emu_pid=(\d+)$/m)?.[1]);
      // Slot leases are durable diagnostics and remain after exit. Accept only
      // the live emulator so a second A/B boot cannot reuse the first boot's PID.
      if (Number.isInteger(pid) && pid > 0 && livePids.has(pid)) matches.add(pid);
    }
  }
  const prefsCandidates = [...new Set([
    path.join(realVmDir, "prefs"),
    path.join(resolvedVmDir, "prefs"),
  ])];
  for (const process of table) {
    const configIdx = process.command.indexOf(" --config ");
    if (configIdx <= 0) continue;
    const before = process.command.slice(0, configIdx);
    const firstToken = before.split(/\s+/)[0];
    const isSheepShaver = path.basename(before) === "SheepShaver"
      || path.basename(firstToken) === "SheepShaver";
    if (!isSheepShaver) continue;
    const after = process.command.slice(configIdx + " --config ".length);
    const ownsPrefs = prefsCandidates.some((prefsPath) =>
      after.startsWith(prefsPath)
      && (after.length === prefsPath.length || /\s/.test(after[prefsPath.length])));
    if (ownsPrefs) matches.add(process.pid);
  }
  return [...matches].sort((left, right) => left - right);
}

function managedEmulatorProcess(vmDir: string): number {
  const matches = managedEmulatorProcesses(vmDir);
  if (matches.length !== 1) {
    throw new Error(`Expected one SheepStation emulator for ${vmDir}, found ${matches.join(",") || "none"}`);
  }
  return matches[0];
}

// The product profile disables diagnostic dumps. DUMP-DONE authenticates a
// dump drain only when armed; it is not a general shutdown marker. The per-run
// wrapper verdict pins the waited exit to this exact boot log, survives slot
// reuse on Restart, and refuses timeouts, crashes and assertion-masked exits.
// This proves process completion, not filesystem cleanliness.
function managedExitEvidence(bootLog: string, expectedExit: number) {
  const runDir = path.dirname(bootLog);
  const fields = (file: string) => Object.fromEntries(fs.readFileSync(file, "utf8")
    .split("\n").filter((line) => line.includes("="))
    .map((line) => [line.slice(0, line.indexOf("=")), line.slice(line.indexOf("=") + 1)]));
  const launchPath = path.join(runDir, "launch");
  if (fs.existsSync(launchPath)) {
    const launch = fields(launchPath);
    expect(launch.dry_run).toBe("0");
    expect(launch.label).toBe("siliconsheep");
    if (!launch.env) throw new Error("Managed launch environment is unmeasured");
    const verdictPath = path.join(runDir, "verdict");
    if (!fs.existsSync(verdictPath)) return null;
    const verdict = fields(verdictPath);
    expect(verdict.schema).toBe("ss-slot-verdict/1");
    expect(fs.realpathSync(verdict.boot_log)).toBe(fs.realpathSync(bootLog));
    expect(verdict.verdict).toBe("NONE");
    expect(verdict.exit).toBe(String(expectedExit));
    const dumpValue = [...(launch.env || "").matchAll(/(?:^|\s)NS_TERM_DUMP=([^\s]+)/g)].at(-1)?.[1];
    const dumpArmed = dumpValue !== undefined && dumpValue !== "0";
    const dumpDone = fs.readFileSync(bootLog, "utf8").includes("[DUMP-DONE]");
    if (dumpArmed && !dumpDone) return null;
    return { bootLog, expectedExit, dumpArmed, dumpDone, verdictPath };
  }
  if (path.basename(runDir) !== "logs") {
    throw new Error(`Managed boot log ${bootLog} has neither a slot launch record nor a VM logs/ parent`);
  }
  const logStat = fs.lstatSync(bootLog);
  if (logStat.isSymbolicLink() || !logStat.isFile() || fs.lstatSync(runDir).isSymbolicLink()) {
    throw new Error(`Managed boot log ${bootLog} is not a regular non-symlink file inside logs/`);
  }
  const vmDir = path.dirname(runDir);
  if (managedEmulatorProcesses(vmDir).length > 0) return null;
  const text = fs.readFileSync(bootLog, "utf8");
  if (/#launch-recovery/.test(text)
    || /(?:^|\n)SIGSEGV(?:\n|$)|\[SIGSEGV\]|\[FATAL\]|\b(?:SIGABRT|Fatal signal|Segmentation fault|Bus error|Assertion failed)\b/.test(text)) {
    throw new Error(`Managed boot log ${bootLog} recorded a crash or recovery failure`);
  }
  if (expectedExit === 0 && !/\[(?:CUDA|PMU)\] authentic guest POWERDOWN/.test(text)) {
    return null;
  }
  const dumpArmed = text.includes("[TERM-DUMP]");
  const dumpDone = text.includes("[DUMP-DONE]");
  if (dumpArmed && !dumpDone) return null;
  return { bootLog, expectedExit, dumpArmed, dumpDone, verdictPath: null };
}

async function measureCpuWindow(
  label: string,
  durationMs: number,
  emulatorPid: number,
  applicationPath: string,
) {
  const realAppPath = fs.existsSync(applicationPath) ? fs.realpathSync(applicationPath) : applicationPath;
  const beforeTable = processTable();
  const app = beforeTable.find((process) => process.command === applicationPath
    || process.command.startsWith(`${applicationPath} `)
    || process.command === realAppPath
    || process.command.startsWith(`${realAppPath} `));
  const emulator = beforeTable.find((process) => process.pid === emulatorPid);
  if (!app || !emulator) throw new Error(`Could not resolve stable processes for ${label}`);
  const beforeApp = processTreeCpuSeconds(app.pid, beforeTable);
  const startedAt = Date.now();
  await browser.pause(durationMs);
  const elapsedMs = Date.now() - startedAt;
  const afterTable = processTable();
  const afterEmulator = afterTable.find((process) => process.pid === emulatorPid);
  if (!afterEmulator) throw new Error(`Emulator ${emulatorPid} exited during ${label}`);
  const afterApp = processTreeCpuSeconds(app.pid, afterTable);
  const percent = (seconds: number) => Number((seconds * 100_000 / elapsedMs).toFixed(2));
  const emulatorCpuSeconds = afterEmulator.cpuSeconds - emulator.cpuSeconds;
  const applicationTreeCpuSeconds = afterApp.cpuSeconds - beforeApp.cpuSeconds;
  const hostCpuSeconds = afterApp.pids.includes(emulatorPid)
    ? Math.max(0, applicationTreeCpuSeconds - emulatorCpuSeconds)
    : applicationTreeCpuSeconds;
  return {
    label,
    elapsedMs,
    emulatorPid,
    applicationPid: app.pid,
    applicationPids: afterApp.pids,
    emulatorCpuPercent: percent(emulatorCpuSeconds),
    // SheepShaver is a descendant of SheepStation's launcher command. Remove
    // it from the aggregate so this number represents manager/WebKit cost
    // instead of double-counting the emulator reported immediately above.
    applicationHostCpuPercent: percent(hostCpuSeconds),
  };
}

function median(values: number[]): number {
  const ordered = [...values].sort((left, right) => left - right);
  const middle = Math.floor(ordered.length / 2);
  return ordered.length % 2 === 0
    ? (ordered[middle - 1] + ordered[middle]) / 2
    : ordered[middle];
}

async function waitForGuestPixels(vmId: string, timeout: number) {
  await browser.waitUntil(async () => {
    try {
      const sample = await captureSdl3FramePixels(vmId, { targetWidth: 160, targetHeight: 120 });
      return sample.width > 0 && sample.height > 0 && inspectRgbaDiversity(sample.rgba).hasPixels;
    } catch {
      return false;
    }
  }, {
    timeout,
    interval: 500,
    timeoutMsg: "SDL3 console did not receive non-black guest pixels",
  });
}

/**
 * The installation target's size in GiB, asked of the backend rather than restated here.
 *
 * WHY: `native_system_disk_bytes` exists precisely so this number lives in one place
 * (`vm::NATIVE_SYSTEM_DISK_BYTES`). Its own doc comment records that the size had been written
 * into three sentences of wizard copy and four lines of the README, all of which had to be found
 * and changed together whenever it moved. Pinning a literal here re-created that defect from the
 * test side: the constant is 4 GiB, this spec asserted "2 GiB", and `make e2e-golden-path`
 * therefore failed on clean main (#1763). Asking the backend keeps the assertion strict -- it
 * still pins an exact string -- without pinning a number that lives somewhere else.
 */
async function nativeSystemDiskGiB(): Promise<number> {
  const bytes = await browser.executeAsync((done: (value: unknown) => void) => {
    const tauri = (window as unknown as {
      __TAURI__?: { core?: { invoke?: (cmd: string) => Promise<number> } };
    }).__TAURI__;
    const invoke = tauri?.core?.invoke;
    if (!invoke) { done(null); return; }
    invoke("native_system_disk_bytes").then(done, () => done(null));
  });
  if (typeof bytes !== "number" || !Number.isFinite(bytes) || bytes <= 0) {
    throw new Error(
      "could not read native_system_disk_bytes from the backend; refusing to guess the "
      + `installation target size (got ${JSON.stringify(bytes)})`);
  }
  return Math.round(bytes / 1024 ** 3);
}

async function sampleGuestCanvas(vmId: string): Promise<number[]> {
  try {
    const sample = await captureSdl3FramePixels(vmId, { targetWidth: 160, targetHeight: 120 });
    return sample.rgba;
  } catch {
    return [];
  }
}

function guestSampleDifference(before: number[], after: number[]): number {
  return rgbaSampleDifference(before, after);
}

function guestSampleRestoration(baseline: number[], created: number[], cleaned: number[]): number {
  return rgbaSampleRestoration(baseline, created, cleaned);
}

async function sampleGuestRegion(vmId: string, box: [number, number, number, number]): Promise<number[]> {
  try {
    const sample = await captureSdl3FramePixels(vmId, { cropBox640: box });
    return sample.rgba;
  } catch {
    return [];
  }
}

function guestRegionRms(left: number[], right: number[]): number {
  return rgbaRegionRms(left, right);
}

async function moveGuestPointer(vmId: string, guestX: number, guestY: number) {
  await sendSdl3Pointer(vmId, guestX, guestY);
  // NewWorld's native relative pointer path converges on an absolute target
  // asynchronously. Preserve the measured bound before clicking a small Finder icon.
  await browser.pause(3_000);
  return { x: guestX, y: guestY };
}

async function typeGuestText(vmId: string, text: string, delayMs = 60) {
  await typeSdl3Text(vmId, text, delayMs);
}

function translatedKeyWasPaired(trace: string, macKeycode: string): boolean {
  return translatedKeyWasPairedForTransport(trace, macKeycode, requestedConsoleTransport());
}

async function setVmWindowVisibility(vmId: string, visible: boolean): Promise<void> {
  await browser.execute(async (args: { id: string; visible: boolean }) => {
    const tauri = window as unknown as {
      __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
    };
    await tauri.__TAURI_INTERNALS__.invoke(args.visible ? "show_vm_window" : "hide_vm_window", { id: args.id });
  }, { id: vmId, visible });
}

async function guestColorDominance(vmId: string): Promise<{ blue: number; red: number }> {
  const sample = await captureSdl3FramePixels(vmId);
  return rgbaColorDominance(sample.rgba);
}

async function guestCanvasSignature(vmId: string): Promise<{ width: number; height: number; hash: string }> {
  const sample = await captureSdl3FramePixels(vmId, { targetWidth: 160, targetHeight: 120 });
  return {
    width: sample.width,
    height: sample.height,
    hash: rgbaSignatureHex(sample.rgba),
  };
}

// #3676: click the Library's Start Up for one Mac only after the Library has rendered it.
// WHY: init() awaits developer tools, the disk-size list, list_vms and checkRunning before the
// first Library render, so right after the WebDriver session starts the main window can have no
// `.vm-row` and no enabled detail-header Start Up. freshClick's 10 s default then fails on a
// slow (loaded) host; one shutdown-stall run failed this way 20 s into the phase and the next
// passed unchanged. The other guest phases already wait for and select the row first
// (install-completion, console-settings, console-routing). Selecting the row also makes the
// detail header belong to this Mac rather than relying on the first-row default.
// The 60 s bound is a wait for the Library, not a boot budget; it does not prove the app's
// startup latency is acceptable, only that the phase no longer races it.
// admission-wait's repeated start() keeps its original direct click for now, pending the flake
// investigation in #3689 (ECONNREFUSED and a scenario 7 heading race, seen on 2026-12-03). The
// helper is not a suspected cause: `select-vm` does nothing for an already-selected id and that
// phase's library holds one Mac. Moving it over is fine once #3689 is understood.
async function startFromLibrary(vmId: string): Promise<void> {
  await browser.tauri.switchWindow("main");
  const row = `.vm-row[data-id="${vmId}"]`;
  await waitForFreshDisplayed(row, { what: "Library row", timeout: 60_000 });
  await freshClick(row, { what: "Library row" });
  await freshClick(`.detail-header button[data-action="launch"][data-id="${vmId}"]`, { what: "Start Up" });
}

async function configureVmInputTrace(vmIds: string[], uiDumpDir?: string) {
  await browser.execute((ids, dumpDir) => {
    // Configure the production per-VM launch environment explicitly. Earlier
    // Console gates accidentally inherited these values from WebKit storage
    // left behind by a manual diagnostic session.
    for (const id of ids) {
      localStorage.setItem(`siliconsheep.debug-env.${id}`, JSON.stringify({
        NS_VNC_INPUT_TRACE: "1",
        NS_INPUT_LOCKOUT: "1",
        // Backend-A is observation-only and services requests from the guest idle hook. The
        // interaction gate needs it to distinguish Finder from the delayed Setup Assistant;
        // pixels or READY alone cannot say which application owns the menu bar.
        ...(dumpDir ? { NS_UI_DUMP_DIR: dumpDir, NS_UI_FOREGROUND_SNAPSHOT: "1" } : {}),
      }));
    }
  }, vmIds, uiDumpDir);
  // The Library caches per-VM debug values during its initial render. Reload
  // after seeding the isolated WebKit store so launch consumes this explicit
  // configuration instead of that already-populated empty cache.
  await browser.refresh();
  await browser.waitUntil(async () => (await $$(".vm-row")).length >= vmIds.length, {
    timeout: 10_000,
    timeoutMsg: "Library did not reload after configuring isolated input traces",
  });
}

interface GuestUiRect {
  left: number;
  top: number;
  right: number;
  bottom: number;
}

interface GuestUiItem {
  type?: string;
  text?: string;
  enabled?: boolean;
  default?: boolean;
  rect: GuestUiRect;
}

interface GuestUiWindow {
  ptr?: string;
  active?: boolean;
  collapsed?: boolean;
  isDialog?: boolean;
  index: number;
  title?: string;
  items?: GuestUiItem[];
  visible?: boolean;
  suspect?: boolean;
  role?: string;
  contentBounds?: GuestUiRect;
}

interface GuestUiSnapshot {
  ticks?: number;
  nonce?: string;
  modalActive?: boolean;
  frontWindowIsDialogRecord?: boolean;
  frontWindowIndex?: number;
  screen?: { width?: number };
  windows?: GuestUiWindow[];
  menuBar?: { menus?: Array<{
    title?: string; enabled?: boolean;
    items?: Array<{ text?: string; enabled?: boolean; cmdKey?: string }>;
  }> };
}

async function requestGuestUiSnapshot(dumpDir: string, timeoutMs = 3_000, foreground = false): Promise<GuestUiSnapshot> {
  fs.mkdirSync(dumpDir, { recursive: true });
  const nonce = randomUUID().replaceAll("-", "").slice(0, 8);
  const done = path.join(dumpDir, "ns_ui.done");
  fs.rmSync(done, { force: true });
  const request = path.join(dumpDir, "ns_ui.req");
  const temporary = path.join(dumpDir, `.ns_ui.req.${nonce}.tmp`);
  fs.writeFileSync(temporary, JSON.stringify({ nonce, backends: ["A"], screenshot: false,
    ...(foreground ? { ownership: "foreground-v1" } : {}),
  }));
  fs.renameSync(temporary, request);

  return waitForGuestUiSnapshot<GuestUiSnapshot>(dumpDir, nonce, timeoutMs, (ms) => browser.pause(ms));
}

async function readFinderContext(
  dump: string, parent: string, previous?: ReturnType<typeof finderContext>,
) {
  const snapshot = await requestGuestUiSnapshot(dump, 10_000, true);
  return finderContext(snapshot, qualifiedFinderOwnsGuest(snapshot), parent, previous);
}

async function openFromFinder(
  vmId: string, dump: string, target: FinderTarget,
  select: () => Promise<unknown>, log?: string,
): Promise<number> {
  let cursor = 0;
  const read = () => requestGuestUiSnapshot(dump, 10_000, true);
  const receipt = await guardedFinderOpen(target, read, select, async () => {
    // Only APP and paired key evidence from this dispatch may witness a successful Open.
    cursor = log ? fs.readFileSync(log, "utf8").length : 0;
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x1f]);
  });
  // This is a dispatch receipt only. Each caller still needs its own outcome witness.
  fs.appendFileSync(path.join(path.dirname(dump), "finder-open-controls.jsonl"),
    JSON.stringify({
      phase: process.env.NS_SILICONSHEEP_UI_TEST_PHASE, vmId,
      dispatchedAt: new Date().toISOString(), transport: requestedConsoleTransport(), ...receipt,
    }) + "\n");
  return cursor;
}

async function runSdl3FrameProbe(
  vmId: string,
  dragStartX: number,
  dragY: number,
  dragStepX: number,
  controlY: number,
  probeBand640: [number, number, number, number],
  steps = 30,
): Promise<{
  samples: number;
  timing: { sent: number; acknowledged: number; captures: number[] }[];
  framePresentSamples: number;
  changedAt: number[];
  lastHash: string;
  pacingWorkloadStartedAt: number;
  pacingWorkloadEndedAt: number;
  deliveredWaypoints: number;
}> {
  const timing: { sent: number; acknowledged: number; captures: number[] }[] = [];
  let samples = 0;
  let framePresentSamples = 0;
  const changedAt: number[] = [];
  let lastHash = "";
  const probeStartedAt = Date.now();
  await sendSdl3Pointer(vmId, dragStartX, dragY);
  await sendSdl3Button(vmId, 0, true);
  const pacingWorkloadStartedAt = Date.now() - probeStartedAt;
  let deliveredWaypoints = 0;
  try {
    for (let step = 1; step <= steps; step += 1) {
      const sent = Date.now();
      const stepDeadline = sent + 100;
      await sendSdl3Pointer(
        vmId,
        dragStartX + step * dragStepX,
        dragY + Math.round((controlY - dragY) * step / steps),
      );
      // Keep driver round trips separate from intervals between changed pixels.
      const captures: number[] = [];
      timing.push({ sent: sent - probeStartedAt, acknowledged: Date.now() - probeStartedAt, captures });
      deliveredWaypoints += 1;
      for (let sub = 0; sub < 4; sub += 1) {
        const beforeCapture = Date.now();
        const sample = await captureSdl3FramePixels(vmId, { cropBox640: probeBand640 });
        captures.push(Date.now() - beforeCapture);
        samples += 1;
        if (sample.width > 0 && sample.height > 0 && sample.rgba.length > 0) {
          framePresentSamples += 1;
          const nextHash = rgbaSignatureHex(sample.rgba);
          if (lastHash && nextHash !== lastHash) {
            changedAt.push(Date.now() - probeStartedAt);
          }
          lastHash = nextHash;
        }
        const remaining = stepDeadline - Date.now();
        if (sub < 3 && remaining > 15) {
          await browser.pause(Math.min(25, remaining));
        }
      }
    }
  } finally {
    await sendSdl3Button(vmId, 0, false).catch(() => {});
  }
  const pacingWorkloadEndedAt = Date.now() - probeStartedAt;
  return {
    timing,
    samples,
    framePresentSamples,
    changedAt,
    lastHash,
    pacingWorkloadStartedAt,
    pacingWorkloadEndedAt,
    deliveredWaypoints,
  };
}

async function establishPacingDesktop(vmId: string, dumpDir: string, artifacts: string): Promise<void> {
  const observations: GuestUiSnapshot[] = [];
  let confirmations = 0;
  // Keep the original eight (3s observation + 700ms settle) envelope, but
  // let one owned reply finish instead of abandoning its nonce after 3s.
  // Census replies can arrive later on a live Finder; they never authorize
  // input or convergence after this shared observation deadline.
  const deadline = Date.now() + 8 * (3_000 + 700);
  try {
    // Six restored windows otherwise leave just two of eight observations
    // for the three required confirmations. Bound input separately from reads.
    let closes = 0;
    while (true) {
      const remaining = deadline - Date.now();
      if (remaining <= 0) break;
      const snapshot = await requestGuestUiSnapshot(dumpDir, remaining, true);
      observations.push(snapshot);
      if (Date.now() >= deadline) break;
      if (!qualifiedFinderOwnsGuest(snapshot)) {
        throw new Error("Pacing Desktop requires qualified foreground Finder; no close shortcut sent");
      }
      if (Date.now() >= deadline) break; // qualification cannot renew authority
      if (!Array.isArray(snapshot.windows) || snapshot.windows.some((window) => typeof window.visible !== "boolean"
        || window.suspect || !window.contentBounds
        || ![window.contentBounds.left, window.contentBounds.top, window.contentBounds.right,
          window.contentBounds.bottom].every(Number.isFinite))) {
        throw new Error("Pacing Desktop window census is unavailable; absence cannot be inferred");
      }
      const visible = snapshot.windows.filter((window) => window.visible && window.role !== "desktop");
      if (visible.some((window) => window.suspect || !window.contentBounds
        || ![window.contentBounds.left, window.contentBounds.top, window.contentBounds.right,
          window.contentBounds.bottom].every(Number.isFinite))) {
        throw new Error("Pacing Desktop window geometry is unavailable; absence cannot be inferred");
      }
      const windows = visible.filter((window) => window.contentBounds!
        .right > window.contentBounds!.left && window.contentBounds!.bottom > window.contentBounds!.top);
      if (windows.length === 0) {
        confirmations += 1;
        if (confirmations >= 3) {
          const sample = await captureSdl3FramePixels(vmId, { includePng: true });
          if (sample.pngBase64) {
            fs.writeFileSync(path.join(artifacts, "console-pacing-desktop.png"), Buffer.from(sample.pngBase64, "base64"));
          }
          return;
        }
      } else {
        confirmations = 0;
        // The snapshot describes only the stably foreground process. A fresh
        // exact front-window identity authorizes Command-W for Finder alone;
        // a modal, suspect window or different owner cannot license this action.
        if (!windows.some((window) => window.index === snapshot.frontWindowIndex && window.title)) {
          throw new Error("Pacing Desktop has no positively identified front Finder window to close");
        }
        if (closes >= 8) break;
        closes += 1;
        await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x0d]);
      }
      await browser.pause(700);
    }
    throw new Error("Pacing Desktop did not obtain three qualified window-free Finder observations");
  } finally {
    fs.writeFileSync(path.join(artifacts, "console-pacing-desktop-ui.json"), JSON.stringify(observations, null, 2));
  }
}

function setupAssistantOwnsGuest(snapshot: GuestUiSnapshot): boolean | null {
  if ((snapshot.windows ?? []).some((window) => window.title === "Mac OS Setup Assistant")) return true;
  if (snapshot.modalActive) return true;
  const menus = (snapshot.menuBar?.menus ?? []).map((menu) => menu.title ?? "");
  // Classic Mac OS gives the menu bar to the front application. An empty menu list is UNKNOWN,
  // while Special positively identifies Finder. This mirrors the installed-target lifecycle
  // driver instead of treating an untitled window or a failed snapshot as the Assistant.
  if (menus.length === 0) return null;
  return !menus.includes("Special");
}

async function clickGuestCoordinate(vmId: string, x: number, y: number): Promise<void> {
  await sendSdl3Pointer(vmId, x, y);
  // NewWorld may still be converging through authentic relative ADB reports.
  // Three seconds is the measured project-wide bound used by click_when_converged.
  await browser.pause(3_000);
  await sendSdl3Button(vmId, 0, true);
  await browser.pause(50);
  await sendSdl3Button(vmId, 0, false);
}

async function settleFirstBootSetupAssistant(vmId: string, dumpDir: string) {
  const evidence = { appeared: false, snapshots: 0, actions: [] as string[], finderConfirmations: 0 };
  // READY names Finder readiness, but Setup Assistant is a delayed Startup Item. Observe a full
  // 20-second appearance window so a lucky early snapshot cannot authorize resize or shutdown.
  const appearanceDeadline = Date.now() + 20_000;
  while (Date.now() < appearanceDeadline) {
    try {
      const snapshot = await requestGuestUiSnapshot(dumpDir);
      evidence.snapshots += 1;
      if ((snapshot.windows ?? []).some((window) => window.title === "Mac OS Setup Assistant")) {
        evidence.appeared = true;
        break;
      }
    } catch {
      // The Assistant can briefly monopolize the guest and starve the idle-hook snapshot service.
      // Silence is not absence, so retain the full appearance deadline.
    }
    await browser.pause(300);
  }
  if (!evidence.appeared) return evidence;

  // Quit is a convergence rather than a fixed key exchange: Cmd-Q may be dropped, and the real
  // Assistant can raise both a quit confirmation and a save alert. Click each on-screen default,
  // otherwise re-issue Cmd-Q, until three independent snapshots give the menu bar back to Finder.
  const deadline = Date.now() + 90_000;
  let lastQuitRequest = 0;
  while (Date.now() < deadline) {
    let snapshot: GuestUiSnapshot;
    try {
      snapshot = await requestGuestUiSnapshot(dumpDir);
      evidence.snapshots += 1;
    } catch {
      await browser.pause(300);
      continue;
    }
    const assistantOwnsGuest = setupAssistantOwnsGuest(snapshot);
    if (assistantOwnsGuest === false) {
      evidence.finderConfirmations += 1;
      if (evidence.finderConfirmations >= 3) return evidence;
      await browser.pause(700);
      continue;
    }
    evidence.finderConfirmations = 0;
    if (assistantOwnsGuest === null) {
      await browser.pause(300);
      continue;
    }
    const front = (snapshot.windows ?? []).find(
      (window) => window.index === snapshot.frontWindowIndex,
    );
    const screenWidth = snapshot.screen?.width ?? 0;
    const defaultButton = (front?.items ?? []).find((item) => item.type === "button"
      && item.enabled !== false && item.default === true
      && item.rect.left >= 0 && item.rect.left < item.rect.right
      && item.rect.right <= screenWidth);
    if (defaultButton) {
      evidence.actions.push(`default:${defaultButton.text || "<unlabelled>"}`);
      await clickGuestCoordinate(
        vmId,
        Math.floor((defaultButton.rect.left + defaultButton.rect.right) / 2),
        Math.floor((defaultButton.rect.top + defaultButton.rect.bottom) / 2),
      );
      await browser.pause(1_000);
      continue;
    }
    if (Date.now() - lastQuitRequest >= 6_000) {
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x0c]); // Command-Q
      evidence.actions.push("command-q");
      lastQuitRequest = Date.now();
    }
    await browser.pause(300);
  }
  throw new Error(`Setup Assistant did not return control to Finder: ${JSON.stringify(evidence)}`);
}

describe("SheepStation packaged WebView", () => {
  const phase = process.env.NS_SILICONSHEEP_UI_TEST_PHASE ?? "create";
  const guest = nativeGoldenGuest(process.env.NS_SILICONSHEEP_UI_TEST_GUEST_RELEASE);

  // The Library state lives on the VM row after the detail-pane redesign.
  // Scope it to the isolated Mac: another row or an elapsed-time suffix must
  // not hide a missing transition for the guest this journey owns.
  const libraryVmState = async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    return $(`.vm-row[data-id="${manifest[0].id}"] .vm-row__state`);
  };

  const shutDownFromLibrary = async (what = "Library Shut Down") => {
    await browser.tauri.switchWindow("main");
    if (!(await $('#context-menu button[data-action="stop"]').isExisting())) {
      await freshClick('button[data-action="vm-actions"]', { what: "Library Actions" });
    }
    await freshClick('#context-menu button[data-action="stop"]', { what });
  };

  afterEach(async () => {
    // console-settings joined this list with #3685: once its lock assertion could pass, the
    // phase reached its end with the guest still running, and the app's teardown orphaned that
    // emulator (sheep boot reparented to launchd, slot lease held) on 2026-12-03.
    if (!["unclassic", "console-lifecycle", "console-optical", "console-exchange", "install-completion", "launch-recovery", "host-3d-policy", "console-settings"].includes(phase)) return;
    try {
      // WHY acceptance must stop explicitly: production intentionally allows a
      // supervised Mac to outlive a Library/Console view. If WebDriver tears
      // down after a failed READY or lifecycle assertion, that correct product
      // behavior would otherwise leave the isolated guest running and make a
      // retry overlap the same writable disk. Use the real Library Shut Down
      // path so wrapper dump/lease cleanup
      // completes before this test process releases host ownership.
      await browser.tauri.switchWindow("main");
      if ((await (await libraryVmState()).getText()).startsWith("Running")) {
        await shutDownFromLibrary("Library Shut Down (lifecycle cleanup)");
        // The clean request is asynchronous and can race a child that already
        // exited. The resulting Stopped transition is the required witness.
        await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
          timeout: 30_000,
          interval: 100,
          timeoutMsg: "Failed Console lifecycle cleanup did not stop its isolated VM",
        });
      }
    } catch (error) {
      // Surface cleanup failure as a test failure; silently leaking an emulator
      // would invalidate the host-exclusive result and the next disk owner.
      throw new Error(`Console lifecycle cleanup failed: ${String(error)}`);
    }
  });

  (phase === "create" ? it : it.skip)("creates a fresh-install Mac through the real wizard", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const iso = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_ISO!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    await browser.tauri.switchWindow("main");
    await waitForFreshDisplayed(".empty-state", { what: "first-run empty Library" });
    const emptyState = await $(".empty-state");
    await expect(emptyState).toHaveText(expect.stringContaining("No Macs yet"));

    await openAssistant({ what: "Library Create button" });

    const apps = process.env.NS_SILICONSHEEP_UI_TEST_UNCLASSIC;
    const steps = apps ? 6 : 5;
    const next = 'button[data-action="wizard-next"]';
    const create = 'button[data-action="target-disk-mode"][data-mode="create"]';
    expect(await freshText("#wizard-step-title")).toBe("How would you like to create your Mac?");
    expect(await freshText(".wizard-page-count")).toBe(`1 / ${steps}`);
    expect(await freshAttr(create, "aria-checked")).toBe("true");
    expect(await freshAttr('[data-action="target-disk-mode"][data-mode="existing"]', "aria-checked")).toBe("false");
    expect(await $('[data-action="experience-tier"]').isExisting()).toBe(false);
    await freshClick(create);
    await waitForFreshEnabled(next);
    await freshClick(next, { what: "continue to OS choices" });

    // The automatic support check can replace #app while we inspect the default selection.
    expect(await freshText("#wizard-step-title")).toBe("What would you like to install?");
    expect(await freshText(".wizard-page-count")).toBe(`2 / ${steps}`);
    expect(await $('[data-action="target-disk-mode"]').isExisting()).toBe(false);
    const faithful = 'button[data-action="experience-tier"][data-tier="faithful922"]';
    expect(await freshAttr('[data-action="experience-tier"][data-tier="os93"]', "aria-checked")).toBe("true");
    expect(await freshAttr(faithful, "aria-checked")).toBe("false");
    expect(await freshAttr('[data-action="experience-tier"][data-tier="legacy"]', "aria-checked")).toBe("false");
    // Golden runs exercise Apple's installer alone, including the 9.2.1 and PRAM-off arms.
    // The tour exercises the default companion route separately.
    await freshClick(faithful);
    await waitForFreshEnabled(next);
    expect(await freshAttr(faithful, "aria-checked")).toBe("true");
    await freshClick(next, { what: "continue to the Apple installer" });

    expect(await freshText(".wizard-page-count")).toBe(`3 / ${steps}`);
    expect(await $("[data-os93-installer-note]").isExisting()).toBe(false);
    await expect($("[data-action='pick-rom']")).not.toExist();
    await expect($("[data-action='pick-rom-override']")).toExist();
    // 46607a319 replaced the "ROM source: automatic from boot media" summary with this copy;
    // with no override the disclosure must still offer, not claim, a different ROM.
    await expect($(".wizard-section")).toHaveText(expect.stringContaining("SheepStation reads its ROM automatically"));
    await expect($(".wizard-section")).toHaveText(expect.stringContaining("Advanced: use a different ROM (optional)"));
    await expect($("#wizard-step-title")).toHaveText("Choose Your Mac OS Installer");
    await expect($(".assistant-choice")).toHaveText(
      expect.stringContaining("Fresh Install"),
    );
    const nativePicker = await browser.tauri.mock("plugin:dialog|open");
    await nativePicker.mockResolvedValue(iso);
    await freshClick('button[data-action="pick-disk"]');
    await browser.waitUntil(async () => {
      const classes = (await freshAttr("[data-wizard-media-verdict]", "class")) ?? "";
      return classes.includes("success") || classes.includes("error");
    }, { timeout: 30_000, timeoutMsg: "media preflight produced no terminal verdict" });
    // The verdict re-renders the step, so read the callout fresh rather than through a handle.
    if (!((await freshAttr("[data-wizard-media-verdict]", "class")) ?? "").includes("success")) {
      throw new Error(`real media preflight rejected the picker result: ${await freshText("[data-wizard-media-verdict]")}`);
    }
    // A manual choice has precedence even when the media itself contains a
    // valid ROM. An ISO is deliberately an invalid override: refuse it instead
    // of silently falling back, then let the user return to automatic mode.
    await freshClick(".wizard-section details > summary");
    await nativePicker.mockResolvedValue(iso);
    await freshClick("[data-action='pick-rom-override']");
    await browser.waitUntil(async () => ((await freshAttr("[data-wizard-media-verdict]", "class")) ?? "").includes("error"),
      { timeout: 30_000, timeoutMsg: "invalid manual ROM was not refused" });
    await waitForFreshDisabled("[data-action='wizard-next']", { what: "wizard Next (invalid manual ROM)" });
    await freshClick(".wizard-section details > summary");
    await freshClick("[data-action='clear-rom-override']");
    await browser.waitUntil(async () => ((await freshAttr("[data-wizard-media-verdict]", "class")) ?? "").includes("success"),
      { timeout: 30_000, timeoutMsg: "returning to automatic ROM selection did not revalidate media" });
    await waitForFreshEnabled('button[data-action="wizard-next"]');
    await expect($("[data-wizard-media-verdict].success")).toBeDisplayed();
    const systemDiskGiB = await nativeSystemDiskGiB();
    await expect($(".install-target-picker")).toHaveText(
      expect.stringContaining(`New ${systemDiskGiB} GiB standalone disk`),
    );
    // #2646: the size menu starts on the backend default and offers the backend's list.
    await expect($("#system-disk-size")).toHaveValue(String(systemDiskGiB));
    const offered = await browser.execute(() => Array.from(
      document.querySelectorAll<HTMLOptionElement>("#system-disk-size option")).map((o) => Number(o.value)));
    const backendChoices = await browser.executeAsync((done: (v: unknown) => void) => {
      const invoke = (window as unknown as {
        __TAURI__?: { core?: { invoke?: (cmd: string) => Promise<unknown> } };
      }).__TAURI__?.core?.invoke;
      if (!invoke) { done(null); return; }
      invoke("native_system_disk_choices").then(done, () => done(null));
    });
    expect(offered).toEqual(backendChoices);
    await freshClick('button[data-action="wizard-next"]', { what: "wizard Next (Boot Media)" });

    await expect($("#wizard-step-title")).toHaveText("Select a Mac Name");
    expect(await freshText(".wizard-page-count")).toBe(`4 / ${steps}`);
    await freshSetValue("#vm-name", guest.journeyName, { what: "Mac Name field" });
    if (guest.release === "921") {
      await freshClick("[data-native-target-choice] summary");
      await selectAssistantTarget(guest.id);
      await expect($("#wizard-target-version")).toHaveText(expect.stringContaining(guest.name));
    }
    // #2681: Remember PRAM settings is offered and ticked by default for 9.2.2; the golden
    // journey can run it Off by unticking, exactly as a user would.
    const nativeNvram = process.env.NS_SILICONSHEEP_UI_TEST_NATIVE_NVRAM === "off" ? "off" : "on";
    if (guest.release === "922") {
      expect(await freshSelected("#native-nvram")).toBe(true);
      await waitForFreshEnabled("#native-nvram", { what: "Remember PRAM settings checkbox" });
      if (nativeNvram === "off") {
        await freshClick("#native-nvram", { what: "untick Remember PRAM settings" });
        expect(await freshSelected("#native-nvram")).toBe(false);
      }
    }
    await freshClick('button[data-action="wizard-next"]', { what: "wizard Next (Mac Name)" });
    if (apps && guest.release === "922") {
      await expect($("#wizard-step-title")).toHaveText("UnClassic");
      expect(await freshText(".wizard-page-count")).toBe("5 / 6");
      expect(await freshSelected("#wizard-unclassic")).toBe(true);
      await browser.saveScreenshot(path.join(artifacts, "webview-unclassic.png"));
      const guide = ".assistant-unclassic-guide";
      await freshClick(guide + " summary");
      await expect($(guide + " p")).toBeDisplayed();
      await browser.saveScreenshot(path.join(artifacts, "webview-unclassic-guide.png"));
      await freshClick(guide + " summary");
      expect(await freshSelected("#wizard-unclassic")).toBe(true);
      if (apps === "off") await freshClick("#wizard-unclassic");
      await freshClick('[data-action="wizard-next"]');
      await expect($(".review-card")).toHaveText(expect.stringContaining(apps === "off" ? "Skip installation" : "Install Linux apps"));
      await freshClick('[data-action="wizard-back"]');
      expect(await freshSelected("#wizard-unclassic")).toBe(apps !== "off");
      await freshClick('[data-action="wizard-next"]');
    }
    await expect($("#wizard-step-title")).toHaveText("Review Your Mac");
    expect(await freshText(".wizard-page-count")).toBe(apps && guest.release === "922" ? "6 / 6" : "5 / 5");
    await expect($(".review-card")).toHaveText(expect.stringContaining(path.basename(iso)));
    expect(await freshText(".review-card")).toContain(`${guest.name} (Faithful)`);
    // #2640: the universal 9.2.2 installer can pre-format the new disk; the 9.2.1 one cannot,
    // so it keeps the blank disk and its Initialize guidance. The check is asynchronous.
    const diskStatus = guest.release === "922" ? "(ready to install)" : "(unformatted)";
    await browser.waitUntil(async () => (await freshText(".review-card"))
      .includes(`New ${systemDiskGiB} GiB standalone disk ${diskStatus}`),
    { timeout: 30_000, timeoutMsg: `Review did not say the new disk is ${diskStatus}` });
    await browser.saveScreenshot(path.join(artifacts, "webview-review.png"));
    await freshClick('button[data-action="wizard-create-only"]');
    // The assistant stays open while a new disk is formatted. Spend the Library
    // settle budget on publication and rendering together, and keep the normal
    // window-close check for the handoff after publication.
    const settleBy = Date.now() + 30_000;
    await browser.waitUntil(() => fs.existsSync(path.join(library, "vms.json"))
      && readManifest(library).length === 1,
    { timeout: 30_000, timeoutMsg: "New Mac did not publish the formatted disk in the Library" });
    await waitForAssistantClosed();

    await browser.waitUntil(async () => {
      try {
        return (await $(".vm-row").getText()).includes(guest.journeyName);
      } catch {
        return false;
      }
    }, { timeout: Math.max(1, settleBy - Date.now()), timeoutMsg: "created VM did not settle in the Library" });

    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    expect(manifest[0].machine_target).toBe("newworld");
    expect(manifest[0].graphics_adapter).toBe("sheepstation");
    expect(manifest[0].ati_graphics).toBe(false);
    expect(manifest[0].r100_graphics).toBe(false);
    expect(manifest[0].graphics_choice_remembered).toBe(true);
    expect(manifest[0].graphics_policy_version).toBe(1);
    if (apps === "on" && guest.release === "922") {
      expect(manifest[0].unclassic.enabled).toBe(true);
      expect(manifest[0].unclassic.token).toMatch(/^[a-f0-9]{32}$/);
    } else {
      expect(manifest[0].unclassic).toBeUndefined();
    }
    expect(manifest[0].storage_topology).toBe("native-separate-v1");
    expect(manifest[0].installer_media).toBe(iso);
    expect(manifest[0].os_target).toBe(guest.id);
    expect(manifest[0].media_rom.family).toBe(guest.family);
    if (guest.release === "922" && nativeNvram === "on") {
      expect(manifest[0].native_nvram_device).toMatch(/^[0-9a-f]{32}$/);
      expect(manifest[0].native_nvram_disabled).toBeUndefined();
    } else {
      expect(manifest[0].native_nvram_device).toBeUndefined();
      // The user's no is recorded for a Mac that could have had it, so no start turns it on.
      if (guest.release === "922") expect(manifest[0].native_nvram_disabled).toBe(true);
    }
    expect(manifest[0].media_rom.source_path).toBe(fs.realpathSync(iso));
    expect(manifest[0].media_rom.md5).toBe(guest.romMd5);
    expect(manifest[0].rom_path).toBe(manifest[0].media_rom.path);
    expect(manifest[0].rom_override).toBeUndefined();
    // #2653: the system disk is named after the Mac; the manifest's path is the only source.
    const systemDisk: string = manifest[0].system_disk;
    expect(path.basename(path.dirname(systemDisk))).toBe(manifest[0].id);
    expect(path.basename(systemDisk)).not.toBe("system.dsk");
    expect(fs.existsSync(systemDisk)).toBe(true);
    expect(manifest[0].system_disk_format).toBe(guest.release === "922" ? "preformatted" : "blank");
    const createdPrefs = fs.readFileSync(path.join(library, manifest[0].id, "prefs"), "utf8");
    expect(createdPrefs).toContain("screen win/800/600\n");
    expect(createdPrefs).toContain("dynamic_resize true\n");
    expect(createdPrefs).toContain("video_mode_list full\n");
  });

  // A separate test from the wizard one above: library-manifest.test.ts executes that test's
  // manifest assertions synchronously, so UI steps cannot follow them in the same body.
  (phase === "create" ? it : it.skip)("sets the golden machine type through Mac Settings", async () => {
    // Pin the profile so a host's power source cannot change which machine this run exercises.
    const machineType = process.env.NS_SILICONSHEEP_UI_TEST_MACHINE_TYPE ?? "desktop";
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    expect(manifest[0].machine_type).toBe("auto");
    // Native profiles omit the default Faithful capability.
    expect(manifest[0].machine_capability).toBeUndefined();
    expect(manifest[0].os93_setup).toBeUndefined();
    const createdId = manifest[0].id as string;
    await freshClick(`button[data-action="settings"][data-id="${createdId}"]`, { what: "Library Mac Settings button" });
    await focusMacSettings(createdId);
    await freshClick('button[data-action="switch-section"][data-section="unclassic"]', { what: "Mac Settings UnClassic" });
    if (manifest[0].unclassic) {
      // An installer can retain the wizard choice, but only an installed
      // Mac can turn UnClassic back on. Exercise that round trip after install.
      expect(await freshSelected("#setting-unclassic")).toBe(true);
    } else {
      await expect($("#setting-unclassic")).not.toExist();
    }
    await freshClick('button[data-action="switch-section"][data-section="general"]', { what: "Mac Settings General" });
    await browser.execute((value: string) => {
      const select = document.querySelector<HTMLSelectElement>("#setting-machine-type");
      if (!select || select.disabled) throw new Error("Machine type is unavailable");
      select.value = value;
      select.dispatchEvent(new Event("change", { bubbles: true }));
    }, machineType);
    await browser.waitUntil(() => readManifest(library)[0].machine_type === machineType, {
      timeout: 10_000, timeoutMsg: `Machine type ${machineType} was not saved`,
    });
    await freshClick('[data-action="back-to-library"]');
    await browser.tauri.switchWindow("main");
  });

  // #2311: these windows re-render by replacing innerHTML, so an element found by one WebDriver
  // call can be detached by the next ("A JavaScript exception occurred when running
  // element/.../click"). That was the local clickFresh helper; #2559 generalised it as
  // freshClick in ../fresh-element.ts, which also refuses to retry a click that may have landed.

  (phase === "ati-settings" ? it : it.skip)("persists the experimental ATI topology through Mac Settings", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;

    await browser.tauri.switchWindow("main");
    await waitForFreshDisplayed(`.vm-row[data-id="${vmId}"]`);
    await freshClick('button[data-action="settings"]', { what: "Library Configure button" });
    await focusMacSettings(vmId);
    await freshClick('button[data-action="switch-section"][data-section="display"]', { what: "Display settings section" });
    await expect($("#setting-graphics-adapter")).toHaveText(expect.stringContaining("SheepStation Display (default)"));
    await expect($("#setting-graphics-adapter")).toHaveText(expect.stringContaining("Standard Display (deprecated)"));
    await expect($("#setting-graphics-adapter")).toHaveText(expect.stringContaining("ATI Rage 128 Pro (deprecated)"));
    await freshClick("#settings-help-graphics-adapters");
    await waitForFreshDisplayed("#settings-help-modal");
    await expect($("#settings-help-modal")).toHaveText(expect.stringContaining("1002:5046 / ATY,Rage128Ps"));
    await expect($("#settings-help-modal")).toHaveText(expect.stringContaining("no separate driver extraction or configuration is required"));
    await expect($("#settings-help-modal")).toHaveText(expect.stringContaining("ATI Radeon R100 / Radeon 7200"));
    await browser.keys("Escape");
    await browser.waitUntil(async () => !await $("#settings-help-modal").isExisting());
    const expectValue = async (selector: string, value: string) => browser.waitUntil(
      () => browser.execute((query) =>
        document.querySelector<HTMLSelectElement>(query)?.value, selector).then((seen) => seen === value),
      { timeoutMsg: `${selector} did not render persisted value ${value}` },
    );
    await expectValue("#setting-graphics-adapter", "sheepstation");
    await browser.execute(() => {
      const select = document.querySelector<HTMLSelectElement>("#setting-graphics-adapter");
      if (!select) throw new Error("graphics adapter selector is absent");
      select.value = "default";
      select.dispatchEvent(new Event("change", { bubbles: true }));
    });
    await browser.waitUntil(() => {
      const saved = readManifest(library);
      return saved[0]?.ati_graphics === false && saved[0]?.r100_graphics === false && saved[0]?.graphics_adapter == null;
    }, { timeoutMsg: "Default Display option did not persist from the SheepStation Display default" });
    await expectValue("#setting-graphics-adapter", "default");
    await browser.execute(() => {
      const select = document.querySelector<HTMLSelectElement>("#setting-graphics-adapter");
      if (!select) throw new Error("ATI product option is absent");
      select.value = "rage128";
      select.dispatchEvent(new Event("change", { bubbles: true }));
    });
    await browser.waitUntil(() => {
      const saved = readManifest(library);
      return saved[0]?.ati_graphics === true && saved[0]?.r100_graphics === false;
    }, { timeoutMsg: "ATI product option did not persist its enabled state" });
    await expectValue("#setting-graphics-adapter", "rage128");
    await expectValue("#setting-host-3d-backend", "auto");
    await browser.execute(() => {
      const select = document.querySelector<HTMLSelectElement>("#setting-host-3d-backend");
      if (!select) throw new Error("Host 3D product selector is absent");
      select.value = "cpu";
      select.dispatchEvent(new Event("change", { bubbles: true }));
    });
    await browser.waitUntil(() => {
      const saved = readManifest(library);
      return saved[0]?.host_3d_backend === "cpu";
    }, { timeoutMsg: "CPU-only Host 3D choice did not persist" });
    await expectValue("#setting-host-3d-backend", "cpu");
    await browser.execute(() => {
      const select = document.querySelector<HTMLSelectElement>("#setting-host-3d-backend");
      if (!select) throw new Error("Host 3D product selector is absent");
      select.value = "auto";
      select.dispatchEvent(new Event("change", { bubbles: true }));
    });
    await browser.waitUntil(() => {
      const saved = readManifest(library);
      return saved[0]?.host_3d_backend == null;
    }, { timeoutMsg: "Automatic Host 3D choice did not clear the CPU override" });
    await expectValue("#setting-host-3d-backend", "auto");

    await browser.execute(() => {
      const select = document.querySelector<HTMLSelectElement>("#setting-graphics-adapter");
      if (!select) throw new Error("graphics adapter selector is absent");
      select.value = "r100";
      select.dispatchEvent(new Event("change", { bubbles: true }));
    });
    await browser.waitUntil(() => {
      const saved = readManifest(library);
      return saved[0]?.ati_graphics === false && saved[0]?.r100_graphics === true;
    }, { timeoutMsg: "experimental R100 option did not persist exclusively" });
    await expectValue("#setting-graphics-adapter", "r100");

    await browser.execute(() => {
      const select = document.querySelector<HTMLSelectElement>("#setting-graphics-adapter");
      if (!select) throw new Error("graphics adapter selector is absent");
      select.value = "default";
      select.dispatchEvent(new Event("change", { bubbles: true }));
    });
    await browser.waitUntil(() => {
      const saved = readManifest(library);
      return saved[0]?.ati_graphics === false && saved[0]?.r100_graphics === false;
    }, { timeoutMsg: "Default Display option did not clear ATI identities" });
    await expectValue("#setting-graphics-adapter", "default");
    const artifacts = process.env.NS_PHASE_ARTIFACT_ROOT
      ?? path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    fs.writeFileSync(path.join(artifacts, "ati-settings.json"), `${JSON.stringify({
      vmId,
      persistedChoices: ["sheepstation:default", "default", "rage128:auto", "rage128:cpu", "rage128:auto", "r100", "default"],
      finalChoice: "default",
    }, null, 2)}\n`);
  });

  (phase === "ati-settings" ? it : it.skip)("starts directly without the retired graphics chooser modal on the invalid fixture", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const profile = readManifest(library)[0];const vmId = profile.id;
    await freshClick('[data-action="back-to-library"]');
    await browser.tauri.switchWindow("main");
    const start = `.detail-header button[data-action="launch"][data-id="${vmId}"]`;
    const beforeLaunch = fs.readFileSync(path.join(library, "vms.json"), "utf8");
    await freshClick(start);
    // This deliberately assets-free fixture has no bootable disk. Its real
    // launch refusal tests the UI/persistence boundary without the retired modal.
    await waitForFreshDisplayed("#error-modal", { timeout: 15_000 });
    expect(await $("#graphics-start-modal").isExisting()).toBe(false);
    await freshClick('#error-modal [data-modal="cancel"]');
    await browser.waitUntil(async () => !await $("#error-modal").isExisting());
    expect(fs.readFileSync(path.join(library, "vms.json"), "utf8")).toBe(beforeLaunch);
    expect(fs.existsSync(path.join(library, vmId, "last_run.log"))).toBe(false);
    const artifacts=phaseArtifactRoot(library);
    const settingsEvidence=path.join(artifacts,"ati-settings.json");
    const settings=JSON.parse(fs.readFileSync(settingsEvidence,"utf8"));
    settings.adapterPersistenceFinalChoice=settings.finalChoice;settings.finalChoice="default";
    settings.startupChooserRetired=true;
    fs.writeFileSync(settingsEvidence,JSON.stringify(settings,null,2)+"\n");
    fs.writeFileSync(path.join(artifacts,"startup-graphics-choice.json"),JSON.stringify({
      scope:"assets-free UI/persistence only; actual launch refused",launchRefusalUnchanged:true,
      startupChooserRetired:true,
    },null,2)+"\n");
  });

  (phase === "host-3d-policy" ? it : it.skip)("launches packaged Automatic and CPU-only host 3D policy", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const vmDir = path.join(library, vmId);
    const activeLogLink = path.join(vmDir, "last_run.log");

    const configure = async (backend: "auto" | "cpu") => {
      await browser.tauri.switchWindow("main");
      await waitForFreshDisplayed(`.vm-row[data-id="${vmId}"]`);
      await freshClick('button[data-action="settings"]');
      const configurationLabel = `configuration-${vmId.replace(/[^a-zA-Z0-9_-]/g, "-")}`;
      await browser.waitUntil(async () => {
        try {
          await browser.tauri.switchWindow(configurationLabel);
          return true;
        } catch {
          return false;
        }
      }, {
        timeoutMsg: "Mac Settings window did not open for Host 3D policy",
      });
      // The product may retain the stopped arm's Console for inspection, making this the third
      // application window on the CPU-only pass. The VM-scoped label is authoritative; a handle
      // count can become true before the requested Mac Settings window exists.
      await freshClick('button[data-action="switch-section"][data-section="display"]');
      if ((await freshValue("#setting-graphics-adapter")) !== "rage128") {
        // Imported Macs use Follow Window Size by default. Native ATI owns a fixed guest
        // framebuffer, so exercise the product's required transition instead of bypassing its
        // conflict guard or rewriting prefs behind the UI.
        if ((await freshValue("#setting-dynamic_resize")) !== "false") {
          await browser.execute(() => {
            const select = document.querySelector<HTMLSelectElement>("#setting-dynamic_resize");
            if (!select) throw new Error("Follow Window Size selector is absent");
            select.value = "false";
            select.dispatchEvent(new Event("change", { bubbles: true }));
          });
          await browser.waitUntil(() => fs.readFileSync(path.join(vmDir, "prefs"), "utf8")
            .includes("dynamic_resize false\n"), {
            timeoutMsg: "Follow Window Size did not turn off before selecting Rage128Ps",
          });
        }
        await browser.execute(() => {
          const select = document.querySelector<HTMLSelectElement>("#setting-graphics-adapter");
          if (!select) throw new Error("graphics adapter selector is absent");
          select.value = "rage128";
          select.dispatchEvent(new Event("change", { bubbles: true }));
        });
        await browser.waitUntil(() => readManifest(library)[0]?.ati_graphics === true, { timeoutMsg: "Rage128Ps choice did not persist" });
      }
      await waitForFreshDisplayed("#setting-host-3d-backend");
      await browser.execute((value) => {
        const select = document.querySelector<HTMLSelectElement>("#setting-host-3d-backend");
        if (!select) throw new Error("Host 3D product selector is absent");
        select.value = value;
        select.dispatchEvent(new Event("change", { bubbles: true }));
      }, backend);
      await browser.waitUntil(() => {
        const saved = readManifest(library)[0];
        return backend === "cpu" ? saved?.host_3d_backend === "cpu" : saved?.host_3d_backend == null;
      }, { timeoutMsg: `${backend} Host 3D policy did not persist` });
      await browser.closeWindow();
      await browser.tauri.switchWindow("main");
    };

    const launchAndReadPolicy = async (backend: "auto" | "cpu") => {
      const previousLog = (() => {
        try { return fs.realpathSync(activeLogLink); } catch { return ""; }
      })();
      const launchedAt = Date.now();
      await freshClick(`button[data-action="launch"][data-id="${vmId}"]`);
      await acceptStartupGraphics();
      await browser.waitUntil(async () => isRunningVmState(await (await libraryVmState()).getText()), {
        timeout: 30_000,
        timeoutMsg: `${backend} Host 3D launch did not reach Running`,
      });
      let activeLog = "";
      await browser.waitUntil(async () => {
        try {
          const candidate = fs.realpathSync(activeLogLink);
          if (candidate === previousLog || fs.statSync(candidate).mtimeMs < launchedAt - 1_000) return false;
          activeLog = candidate;
          const text = fs.readFileSync(candidate, "utf8");
          return text.includes(`[ATI-HOST-3D] requested=${backend}`);
        } catch {
          return false;
        }
      }, {
        timeout: 90_000,
        interval: 100,
        timeoutMsg: `${backend} launch did not publish its resolved Host 3D backend`,
      });
      const text = fs.readFileSync(activeLog, "utf8");
      if (backend === "auto") {
        expect(text).toContain("[ATI-HOST-3D] requested=auto platform=metal");
        expect(text).toContain("[ATI-HOST-3D-DEFER] armed");
      } else {
        // #3695: since #970 `platform=` names the renderer of the REQUESTED backend
        // (AtiPM4HostPlatformRendererName, ati_pm4_host_platform_macos.mm), and CPU-only has
        // none. The old `platform=metal` came from #894, which always asked about AUTO. CPU-only
        // must resolve to cpu and must not arm the Metal deferral queue.
        expect(text).toContain("[ATI-HOST-3D] requested=cpu platform=none resolved=cpu");
        expect(text).not.toContain("[ATI-HOST-3D-DEFER] armed");
      }
      await shutDownFromLibrary();
      try { await browser.acceptAlert(); } catch { /* already stopped */ }
      await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
        timeout: 30_000,
        timeoutMsg: `${backend} Host 3D policy fixture did not stop`,
      });
      return { backend, activeLog, resolved: text.match(/\[ATI-HOST-3D\][^\n]*/)?.[0] || "", queueArmed: text.includes("[ATI-HOST-3D-DEFER] armed") };
    };

    // Seed stale diagnostics exactly as a prior manual session could. The product setting must
    // own both selectors: Automatic removes them, while CPU-only authors only the backend.
    await browser.tauri.switchWindow("main");
    await browser.execute((id) => localStorage.setItem(
      `siliconsheep.debug-env.${id}`,
      JSON.stringify({ NS_M18_RAGE128PS_3D_BACKEND: "cpu", NS_M18_RAGE128PS_3D_DEFER: "0" }),
    ), vmId);
    await browser.refresh();
    await configure("auto");
    const automatic = await launchAndReadPolicy("auto");
    await configure("cpu");
    const cpu = await launchAndReadPolicy("cpu");
    fs.writeFileSync(path.join(artifacts, "host-3d-policy.json"), `${JSON.stringify({
      vmId,
      staleDiagnosticsSeeded: true,
      automatic,
      cpu,
      verdict: "PASS",
    }, null, 2)}\n`);
  });

  (["return", "console-close", "console-lifecycle", "console-optical", "console-exchange"].includes(phase) ? it : it.skip)("reopens the installed Mac and exercises its Console lifecycle", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = phaseArtifactRoot(library);
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const vmName = manifest[0].name as string;
    const nativeDump = path.join(artifacts, "console-lifecycle-ui");
    const nativeWitness = {
      schema: 1, nonce: process.env.NS_GOLDEN_HOST_REFUSAL_NONCE ?? "", vmId,
      expectedOn: process.env.NS_SILICONSHEEP_UI_TEST_NATIVE_NVRAM !== "off",
      restartMode: "same-pid",
      samples: [] as (ReturnType<typeof nativeServiceWitness> & { leg: string; bootLogBytes?: number })[],
    };
    const recordNativeService = async (bootLog: string, leg: string) => {
      let proof: ReturnType<typeof nativeServiceWitness>;
      try {
        // A matching OFF snapshot arrived just after the old ten-second deadline under load.
        // Allow a bounded thirty seconds; both publication nonces must still match this request.
        const snapshot = await requestGuestUiSnapshot(nativeDump, 30_000);
        proof = nativeServiceWitness(snapshot, nativeWitness.expectedOn, bootLog);
      } catch (error) {
        proof = { ...nativeServiceWitness(null, nativeWitness.expectedOn, bootLog), reason: String(error) };
      }
      let bootLogBytes: number | undefined;
      try {
        bootLogBytes = fs.statSync(bootLog).size;
      } catch {
        bootLogBytes = undefined;
      }
      nativeWitness.samples.push({ leg, ...proof, ...(bootLogBytes !== undefined ? { bootLogBytes } : {}) });
      fs.writeFileSync(path.join(artifacts, "native-nvram-lifecycle.json"),
        `${JSON.stringify(nativeWitness, null, 2)}\n`);
      expect(proof.verdict).toBe("PASS");
    };

    await browser.tauri.switchWindow("main");
    await browser.waitUntil(async () => {
      try {
        const rowText = await $(`.vm-row[data-id="${vmId}"]`).getText();
        const systemText = await $(`.vm-row[data-id="${vmId}"] .vm-row__meta`).getText();
        return rowText.includes(vmName) && systemText.includes(guest.name);
      } catch {
        return false;
      }
    }, { timeoutMsg: "installed VM did not settle in the returning Library" });

    if (["console-lifecycle", "console-optical", "console-exchange"].includes(phase)) {
      await browser.execute((id, traceInput, nativeDumpDir) => {
        // WHY clear instead of inheriting: WebKit storage intentionally retains
        // per-VM diagnostic overlays across packaged sessions. A fixture used
        // by an earlier input gate can therefore carry NS_INPUT_LOCKOUT or
        // tracing into this lifecycle run even though no test requested it.
        // Restart/shutdown acceptance must exercise the ordinary production
        // profile, not scaffolding left by an unrelated interaction probe.
        if (traceInput) {
          // Removable-media acceptance must distinguish a Finder/device refusal from
          // a key or click that never reached the selected guest transport.
          // This default-off producer trace records delivery without changing
          // input routing or locking out normal host input.
          localStorage.setItem(`siliconsheep.debug-env.${id}`, JSON.stringify({
            NS_VNC_INPUT_TRACE: "1", NS_UI_DUMP_DIR: nativeDumpDir, NS_UI_FOREGROUND_SNAPSHOT: "1",
          }));
        } else if (nativeDumpDir) {
          // Passive, nonce-paired service reads on both sides of authentic
          // same-PID Restart (#3360).
          const debugEnv: Record<string, string> = {
            NS_UI_DUMP_DIR: nativeDumpDir,
            NS_UI_FOREGROUND_SNAPSHOT: "1",
          };
          localStorage.setItem(`siliconsheep.debug-env.${id}`, JSON.stringify(debugEnv));
        } else {
          localStorage.removeItem(`siliconsheep.debug-env.${id}`);
        }
      }, vmId, ["console-optical", "console-exchange"].includes(phase),
      nativeDump);
      await browser.refresh();
      await browser.waitUntil(async () => (await $(`.vm-row[data-id="${vmId}"]`)).isDisplayed(), {
        timeout: 10_000,
        timeoutMsg: "Library did not reload after clearing lifecycle diagnostic overlays",
      });
    }

    if (phase === "return") {
      const shared = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_SHARED!);
      const canonicalShared = fs.realpathSync(shared);
      await expect((await libraryVmState())).toHaveText("Stopped");
      await freshClick('button[data-action="settings"]', { what: "Library Configure button" });
      await focusMacSettings(vmId);
      await freshClick('button[data-action="switch-section"][data-section="shared-folder"]', { what: "Shared Folders settings" });
      const nativePicker = await browser.tauri.mock("plugin:dialog|open");
      await nativePicker.mockResolvedValue(shared);
      await freshClick('button[data-action="pick-setting-extfs"]', { what: "Shared Folder picker" });
      await browser.waitUntil(async () => (await $(".configuration-window .file-path").getText()) === canonicalShared, {
        timeoutMsg: "Shared Folder control did not show the selected isolated folder",
      });
      await browser.saveScreenshot(path.join(artifacts, `webview-${phase}-settings.png`));
      expect(fs.readFileSync(path.join(library, vmId, "prefs"), "utf8")).toContain(`extfs ${canonicalShared}\n`);

      // Retire the picker mock while its owning Console is still selected. Leaving a mock
      // registered across window teardown previously broke later service mock updates.
      await nativePicker.mockRestore();
      await freshClick('[data-action="back-to-library"]', { what: "Done with shared-folder settings" });
      await browser.tauri.switchWindow("main");
    }
    // Fresh: the Library re-renders after the switch back from the closed Mac Settings window.
    await waitForFreshDisplayed('button[data-action="launch"]', { what: "Library Start button" });
    await freshClick('button[data-action="launch"]', { what: "Library Start button" });
    await acceptStartupGraphics();
    await browser.waitUntil(async () => (await (await libraryVmState()).getText()).startsWith("Running"), {
      timeout: 30_000,
      timeoutMsg: "Returning WebView Start did not reach the production running state",
    });
    await browser.saveScreenshot(path.join(artifacts, `webview-${phase}-running.png`));

    await waitForSdl3RunningPanel(vmId);
    expect(await browser.getWindowHandles()).toHaveLength(1);
    await waitForGuestPixels(vmId, 45_000);
    const initialGuestFrame = await captureSdl3FramePixels(vmId);
    expect(initialGuestFrame.width).toBeGreaterThan(0);
    expect(initialGuestFrame.height).toBeGreaterThan(0);

    // Toggle Lock Resolution inside Library's SDL3 running controls and verify the
    // pressed state flips cleanly both directions before restoring its initial value.
    const lockButtonSelector = '.sdl3-running-panel button[data-action="toggle-sdl3-resolution-lock"]';
    await waitForFreshDisplayed(lockButtonSelector);
    const initialLocked = await $(lockButtonSelector).getAttribute("aria-pressed");
    if (initialLocked !== "true" && initialLocked !== "false") {
      throw new Error(`Lock Resolution button has invalid aria-pressed state: ${String(initialLocked)}`);
    }
    const flippedLocked = initialLocked === "true" ? "false" : "true";
    await freshClick(lockButtonSelector, { what: "Lock Resolution first toggle" });
    await browser.waitUntil(async () => (await $(lockButtonSelector).getAttribute("aria-pressed")) === flippedLocked, {
      timeout: 5_000,
      interval: 100,
      timeoutMsg: "Lock Resolution first toggle did not update aria-pressed",
    });
    await freshClick(lockButtonSelector, { what: "Lock Resolution second toggle" });
    await browser.waitUntil(async () => (await $(lockButtonSelector).getAttribute("aria-pressed")) === initialLocked, {
      timeout: 5_000,
      interval: 100,
      timeoutMsg: "Lock Resolution second toggle did not restore aria-pressed",
    });

    await waitForFreshDisplayed('.sdl3-running-panel [data-device-activity="optical"]');
    await waitForFreshDisplayed('.sdl3-running-panel [data-device-activity="system"]');

    if (phase === "console-lifecycle") {
      await browser.saveScreenshot(path.join(artifacts, "webview-running-console-navigation.png"));
      const { identity } = readExactManagedLog(path.join(library, vmId), process.env.NS_SLOT_BINARY, processTable());
      const hostMenu = runHostMenuCheck({
        processName: "SheepShaver",
        processId: identity.emulatorPid,
        checkToolbar: true,
        jsonOut: path.join(artifacts, "host-menu-check.json"),
      });
      if (hostMenu.status === 0) {
        const evidence = hostMenu.evidence as {
          everyParentOpenable?: boolean;
          toolbarCount?: number;
          toolbarButtons?: number;
        } | null;
        expect(evidence?.everyParentOpenable).toBe(true);
        expect(evidence?.toolbarCount ?? 0).toBeGreaterThanOrEqual(1);
        expect(evidence?.toolbarButtons ?? 0).toBeGreaterThanOrEqual(1);
      } else if (/assistive access|Accessibility permission/i.test(`${hostMenu.stderr}\n${hostMenu.stdout}`) && process.env.NS_REQUIRE_HOST_MENU_CHECK !== "1") {
        fs.writeFileSync(path.join(artifacts, "host-menu-check-unmeasured.txt"), `${hostMenu.stdout}\n${hostMenu.stderr}\n`);
      } else {
        throw new Error(`host-menu-check.sh failed (status=${String(hostMenu.status)}): ${hostMenu.stderr || hostMenu.stdout}`);
      }

      await freshClick('.sdl3-running-panel [data-action="open-display-settings"]');
      await focusMacSettings(vmId);
      await freshClick('.console-settings__tab[data-section="memory"]');
      await waitForFreshDisplayed(".configuration-lock-note");
      await expect($(".configuration-lock-note")).toHaveText(expect.stringContaining("Shut down"));
      await browser.saveScreenshot(path.join(artifacts, "webview-running-mac-settings.png"));
      for (const section of ["display", "advanced"]) {
        await freshClick(`.console-settings__tab[data-section="${section}"]`);
        await waitForFreshDisplayed(`.configuration-content--${section}`);
        const notices = await browser.execute(() => Array.from(document.querySelectorAll<HTMLElement>(
          '.console-settings__note, .configuration-lock-note')).filter(el => el.getBoundingClientRect().height > 0)
          .map(el => el.textContent?.trim() || ''));
        expect(notices).toHaveLength(1);
        await browser.saveScreenshot(path.join(artifacts, `webview-running-${section}-editor.png`));
        if (section === "display") {
          await waitForFreshEnabled("#settings-help-graphics-adapters", { what: "graphics adapters help button" });
          await freshClick('#settings-help-graphics-adapters');
          await waitForFreshDisplayed("#settings-help-modal");
          await browser.saveScreenshot(path.join(artifacts, "webview-running-display-help.png"));
          await browser.keys("Escape");
          await browser.waitUntil(async () => !(await $('#settings-help-modal').isExisting()));
        } else {
          await waitForFreshEnabled('[data-action="open-app-settings"]', { what: "open app settings button" });
        }
      }
      await freshClick('[data-action="back-to-library"]');
      await focusLibraryRunningPanel(vmId);
    }

    let rememberedWindowSize: { width: number; height: number } | null = null;
    if (phase === "return" || phase === "console-lifecycle") {
      // Window state belongs to this stable Mac identity and the native SDL3 window, not a
      // secondary WebView. Exercise normal geometry, both fullscreen directions, and close/reopen.
      const initialFrame = await sdl3WindowFrame(vmId);
      await setSdl3WindowFrame(vmId, {
        x: initialFrame.x,
        y: initialFrame.y,
        width: 860,
        height: 640,
        setPos: false,
      });
      await browser.waitUntil(async () => browser.execute((id) => {
        const raw = localStorage.getItem(`siliconsheep.console-window.${id}`);
        if (!raw) return false;
        const state = JSON.parse(raw) as { width?: number; height?: number; x?: number; y?: number; fullscreen?: boolean };
        return Number.isFinite(state.x) && Number.isFinite(state.y) &&
          Number.isFinite(state.width) && Number.isFinite(state.height) && state.fullscreen === false;
      }, vmId), {
        timeout: 5_000,
        interval: 100,
        timeoutMsg: "SDL3 Console did not persist its normal per-Mac window geometry",
      });
      const normalFrame = await sdl3WindowFrame(vmId);
      rememberedWindowSize = { width: normalFrame.width, height: normalFrame.height };

      const fullscreenBtnSelector = '.sdl3-running-panel button[data-action="toggle-sdl3-fullscreen"]';
      const [screenWidth, screenHeight] = await browser.execute(() => [screen.availWidth, screen.availHeight]);
      await freshClick(fullscreenBtnSelector, { what: "SDL3 Full Screen toggle" });
      await browser.waitUntil(async () => {
        const frame = await sdl3WindowFrame(vmId);
        const persisted = await browser.execute((id) => JSON.parse(
          localStorage.getItem(`siliconsheep.console-window.${id}`) || "null")?.fullscreen, vmId);
        // Check against the SDL3 Console window's own display bounds when present,
        // falling back to the WebView's screen dimensions if zero/absent (multi-display
        // setups can place the WebView and SDL3 Console on different displays).
        // Allow up to 64 px height inset for macOS "Always Show Menu Bar in Full Screen"
        // below a notched camera housing (observed 1034 px vs usable 1073 px, 39 px inset).
        const targetW = (frame.display_width && frame.display_width > 0) ? frame.display_width : screenWidth;
        const targetH = (frame.display_height && frame.display_height > 0) ? frame.display_height : screenHeight;
        return persisted === true && frame.fullscreen && frame.width >= targetW - 2 && frame.height >= targetH - 64;
      }, {
        timeout: 20_000,
        interval: 100,
        timeoutMsg: "SDL3 Console did not enter and persist native fullscreen state",
      }).catch(async () => {
        const label = await $(fullscreenBtnSelector).getText();
        const persisted = await browser.execute((id) => JSON.parse(
          localStorage.getItem(`siliconsheep.console-window.${id}`) || "null")?.fullscreen, vmId);
        const frame = await sdl3WindowFrame(vmId);
        throw new Error(
          `SDL3 Console did not enter and persist native fullscreen state: ` +
          `label=${JSON.stringify(label)} persisted=${JSON.stringify(persisted)} ` +
          `frame=${JSON.stringify(frame)} screen=[${screenWidth},${screenHeight}]`,
        );
      });
      // The persisted frame can update on focus loss before the button renders.
      await expect($(fullscreenBtnSelector)).toHaveText("Exit Full Screen");
      const sizeAfterEntering = await sdl3WindowFrame(vmId);
      const exitTargetW = (sizeAfterEntering.display_width && sizeAfterEntering.display_width > 0)
        ? sizeAfterEntering.display_width
        : screenWidth;

      await freshClick(fullscreenBtnSelector, { what: "SDL3 Exit Full Screen toggle" });
      const exitState = async () => ({
        persisted: await browser.execute((id) => JSON.parse(
          localStorage.getItem(`siliconsheep.console-window.${id}`) || "null")?.fullscreen, vmId),
        frame: await sdl3WindowFrame(vmId),
        screen: await browser.execute(() => [screen.width, screen.height]),
        toasts: await browser.execute(() => [...document.querySelectorAll("#toast-container .toast")]
          .map((node) => node.textContent || "").join(" | ")),
      });
      try {
        await browser.waitUntil(async () => {
          const now = await exitState();
          const nowTargetW = (now.frame.display_width && now.frame.display_width > 0)
            ? now.frame.display_width
            : exitTargetW;
          return now.persisted === false && !now.frame.fullscreen &&
            now.frame.width < nowTargetW - 2;
        }, { timeout: 10_000, interval: 100, timeoutMsg: "SDL3 exit-fullscreen never settled" });
      } catch {
        const now = await exitState();
        throw new Error(
          `SDL3 Console did not exit and persist native fullscreen state: ` +
          `label=${JSON.stringify(await $(fullscreenBtnSelector).getText())} persisted=${JSON.stringify(now.persisted)} ` +
          `frameNow=${JSON.stringify(now.frame)} screen=${JSON.stringify(now.screen)} ` +
          `frameAfterEntering=${JSON.stringify(sizeAfterEntering)} toasts=${JSON.stringify(now.toasts)}`,
        );
      }
      await expect($(fullscreenBtnSelector)).toHaveText("Full Screen");
    }

    await expect((await libraryVmState())).toHaveText(expect.stringMatching(RUNNING_VM_STATE));
    await expect($('.detail-header__actions [data-action="console-power"]')).toHaveText("Power…");
    await expect($('.detail-header__actions [data-action="show-vm"]')).toHaveText("Bring Display to Front");

    const beforeCloseWindowSize = rememberedWindowSize ? await sdl3WindowFrame(vmId) : undefined;
    let closeFramebuffer: number[] | null = null;

    // Request close of the native SDL3 window through the ui-acceptance close hook so the
    // supervised process stays alive while WebDriver drives #console-close-modal on main.
    await requestSdl3CloseModal(vmId);
    await waitForFreshDisplayed("#console-close-modal");
    await expect($("#console-close-modal")).toHaveText(expect.stringContaining("Keep Running"));
    await expect($("#console-close-modal")).toHaveText(expect.stringContaining("Shut Down & Close"));
    await expect($("#console-close-modal")).toHaveText(expect.stringContaining("Force Stop & Close"));
    await browser.saveScreenshot(path.join(artifacts, "webview-console-close-decision.png"));
    if (rememberedWindowSize) {
      await browser.pause(500);
      let previousSize: typeof rememberedWindowSize | undefined;
      await browser.waitUntil(async () => {
        const frame = await sdl3WindowFrame(vmId);
        const stable = previousSize?.width === frame.width && previousSize?.height === frame.height;
        previousSize = { width: frame.width, height: frame.height };
        if (stable) rememberedWindowSize = previousSize;
        return stable;
      }, {
        timeout: 5_000,
        interval: 300,
        timeoutMsg: "SDL3 Console size did not settle at the Keep Running close decision",
      });
      const frameSample = await captureSdl3FramePixels(vmId);
      closeFramebuffer = [frameSample.width, frameSample.height];
    }
    await freshClick('button[data-close-decision="keep-running"]');
    await browser.waitUntil(async () => !(await $("#console-close-modal").isExisting()), {
      timeoutMsg: "Keep Running did not dismiss the close decision modal",
    });
    expect(await browser.getWindowHandles()).toHaveLength(1);
    await expect((await libraryVmState())).toHaveText(expect.stringMatching(RUNNING_VM_STATE));
    expect(await browser.execute(() => Array.from(document.querySelectorAll<HTMLElement>(
      '.cc-toolbar .btn, .detail-header__actions .btn')).map(button => button.dataset.action)))
      .toEqual(["wizard", "settings", "console-power", "show-vm"]);
    expect(await $('.library-recovery').isExisting()).toBe(false);
    // The Library preserves its scroll position, and Snapshots can extend below the fold.
    // The primary controls must all fit when scrolled into view.
    expect(await browser.execute(() => {
      const detail = document.querySelector(".cc-detail");
      const actions = detail?.querySelector(".detail-header__actions");
      if (!detail || !actions) return false;
      actions.scrollIntoView({ block: "nearest" });
      const pane = detail.getBoundingClientRect();
      const header = actions.getBoundingClientRect();
      return header.height > 0 && header.top >= pane.top - 1 && header.bottom <= pane.bottom + 1;
    })).toBe(true);
    await browser.saveScreenshot(path.join(artifacts, `webview-${phase}-chooser.png`));
    await freshClick('button[data-action="vm-actions"]');
    await expect($('#context-menu button[data-action="stop"]')).toHaveText("Shut Down");
    await expect($('#context-menu button[data-action="force-stop"]')).toHaveText("Force Stop");
    await browser.saveScreenshot(path.join(artifacts, `webview-${phase}-chooser-actions.png`));
    await browser.keys("Escape");
    await freshClick('button[data-action="show-vm"]');
    await waitForSdl3RunningPanel(vmId);
    await waitForGuestPixels(vmId, 10_000);
    await freshClick('button[data-action="console-power"]');
    await waitForFreshDisplayed("#console-power-modal");
    await expect($("#console-power-modal")).toHaveText(expect.stringContaining("Restart"));
    await expect($("#console-power-modal")).toHaveText(expect.stringContaining("Shut Down"));
    await expect($("#console-power-modal")).toHaveText(expect.stringContaining("Force Stop"));
    await browser.saveScreenshot(path.join(artifacts, "webview-console-power.png"));
    await freshClick('button[data-power-decision="cancel"]');
    await $("#console-power-modal").waitForDisplayed({ reverse: true });
    if (rememberedWindowSize) {
      await browser.waitUntil(async () => {
        const frame = await sdl3WindowFrame(vmId);
        return Math.abs(frame.width - rememberedWindowSize!.width) <= 8 &&
          Math.abs(frame.height - rememberedWindowSize!.height) <= 8;
      }, {
        timeout: 5_000,
        interval: 100,
        timeoutMsg: "SDL3 Console did not restore its remembered native size",
      }).catch(async () => {
        const actual = await sdl3WindowFrame(vmId);
        const persisted = await browser.execute((id) => localStorage.getItem(
          `siliconsheep.console-window.${id}`), vmId);
        const screenSize = await browser.execute(() => [screen.width, screen.height]);
        throw new Error(
          `SDL3 Console did not restore its remembered native size: ` +
          `before=${JSON.stringify(beforeCloseWindowSize)} atClose=${JSON.stringify(rememberedWindowSize)} ` +
          `actual=${JSON.stringify(actual)} ` +
          `screen=${JSON.stringify(screenSize)} persisted=${persisted}`,
        );
      });
      const restoredWindowSize = await sdl3WindowFrame(vmId);
      if (Math.abs(restoredWindowSize.width - rememberedWindowSize.width) > 8 ||
          Math.abs(restoredWindowSize.height - rememberedWindowSize.height) > 8) {
        const late = await captureSdl3FramePixels(vmId);
        throw new Error(
          `SDL3 Console moved after matching its remembered size: atClose=${JSON.stringify(rememberedWindowSize)} ` +
          `restored=${JSON.stringify(restoredWindowSize)} before=${JSON.stringify(beforeCloseWindowSize)} ` +
          `closeFramebuffer=${JSON.stringify(closeFramebuffer)} lateFrame=[${late.width},${late.height}]`,
        );
      }
      expect(await $('.sdl3-running-panel button[data-action="toggle-sdl3-fullscreen"]').getText()).toBe("Full Screen");
      const persistedWindowState = await browser.execute((id) =>
        JSON.parse(localStorage.getItem(`siliconsheep.console-window.${id}`) || "null"), vmId);
      fs.writeFileSync(path.join(artifacts, "console-window-state.json"), `${JSON.stringify({
        rememberedWindowSize,
        beforeCloseWindowSize,
        restoredWindowSize,
        persistedWindowState,
        fullscreenRoundTrip: true,
      }, null, 2)}\n`);
    }

    // Lifecycle chrome is testable before guest readiness. Guest pixels and the active log
    // become prerequisites only when the journey crosses into a guest-owned shutdown claim.
    await waitForGuestPixels(vmId, 45_000);
    const activeLogLink = path.join(library, vmId, "last_run.log");
    let activeLog = fs.realpathSync(activeLogLink);
    const shutdownMarker = "[BOOT] host shutdown requested — ADB Power key down";
    await browser.saveScreenshot(path.join(artifacts, `webview-${phase}-console.png`));

    // SIGUSR1 is latched immediately, but SheepShaver deliberately injects
    // the ADB Power key only from the guest idle hook. Qualify the real Finder
    // boundary before measuring that consumer; early Welcome pixels are not a
    // claim that the Shutdown Manager can already service the request.
    await browser.waitUntil(async () =>
      fs.realpathSync(activeLogLink) === activeLog &&
      fs.readFileSync(activeLog, "utf8").includes("[READY] desktop settled"), {
      timeout: 120_000,
      interval: 250,
      timeoutMsg: "Installed guest did not reach the authentic settled Finder boundary before shutdown",
    });
    if (["console-exchange", "console-optical"].includes(phase)) {
      // READY is the guest-owned Finder boundary, while the Control Strip Extension
      // and Finder icons can still be drawing just after READY. Wait until Finder's
      // menu bar, desktop icons, and SHM frame have converged before sending input.
      await browser.waitUntil(async () => {
        const menuStrip = await sampleGuestRegion(vmId, [0, 0, 640, 20]);
        if (menuStrip.length === 0) return false;
        let total = 0;
        for (let offset = 0; offset < menuStrip.length; offset += 4) {
          total += (menuStrip[offset] + menuStrip[offset + 1] + menuStrip[offset + 2]) / 3;
        }
        return total / (menuStrip.length / 4) >= 150;
      }, {
        timeout: 60_000,
        interval: 250,
        timeoutMsg: "Console did not render Finder's post-READY menu bar",
      });
      await browser.waitUntil(async () => {
        const crop = await captureSdl3FramePixels(vmId, { cropBox640: [500, 30, 640, 470] });
        if (crop.rgba.length === 0) return false;
        let bright = 0;
        for (let offset = 0; offset < crop.rgba.length; offset += 4) {
          if (crop.rgba[offset] >= 200 && crop.rgba[offset + 1] >= 200 && crop.rgba[offset + 2] >= 200) bright += 1;
        }
        return bright >= 100;
      }, {
        timeout: 60_000,
        interval: 250,
        timeoutMsg: "Console did not finish rendering Finder's desktop icons",
      });
      let previousSample = await sampleGuestCanvas(vmId);
      let stableSamples = 0;
      await browser.waitUntil(async () => {
        const currentSample = await sampleGuestCanvas(vmId);
        if (guestSampleDifference(previousSample, currentSample) < 0.0005) stableSamples += 1;
        else stableSamples = 0;
        previousSample = currentSample;
        return stableSamples >= 3;
      }, {
        timeout: 60_000,
        interval: 500,
        timeoutMsg: "Finder framebuffer did not settle after authentic READY",
      });
      await browser.saveScreenshot(path.join(artifacts, `webview-${phase}-desktop.png`));
    }

    if (phase === "console-exchange") {
      const configuredExchange = manifest[0].exchange_disk as string | undefined;
      if (!configuredExchange) throw new Error("Console Exchange journey requires a managed Exchange Disk");
      const exchangeDisk = fs.realpathSync(configuredExchange);
      expect(exchangeDisk).toBe(fs.realpathSync(path.join(library, vmId, "exchange.dsk")));
      await expect($('[data-device-activity="exchange"]')).toHaveText(
        expect.stringContaining(path.basename(exchangeDisk)),
      );

      // Use Finder's name selection, as the dedicated packaged Exchange gate
      // does, rather than binding this Console acceptance to an icon slot. VM
      // desktop layout is guest-persisted state and can legitimately move.
      // Command-A is also unsuitable because it selects Control Strip aliases
      // and can create unrelated application/modal activity.
      const interactionLogStart = fs.readFileSync(activeLog, "utf8").length;
      // A passive noVNC hover intentionally does not force mousebus=auto away
      // from USB. This fixture can finish without HID configuration, so make
      // the deliberate blank-desktop click choose its documented ADB fallback
      // before relying on Finder's subsequent keyboard selection.
      // Match the dedicated Exchange lifecycle driver's measured empty
      // desktop point. The bottom-right region can be owned by Control Strip.
      const blankPoint = await moveGuestPointer(vmId, 300, 300);
      await clickGuestCoordinate(vmId, blankPoint.x, blankPoint.y);
      const exchangeWindowBox: [number, number, number, number] = [0, 0, 430, 300];
      const desktopWindowRegion = await sampleGuestRegion(vmId, exchangeWindowBox);
      let finderOpenedExchange = false;
      let openStart = 0;
      for (let attempt = 0; attempt < 3 && !finderOpenedExchange; attempt += 1) {
        openStart = await openFromFinder(vmId, nativeDump, "Exchange", async () => {
          await typeGuestText(vmId, "NewSheep Exchange");
          await browser.pause(2_000); // Finder type-to-select pacing, no selection acknowledgement
        }, activeLog);
        try {
          await browser.waitUntil(async () => /\[APP\] frontApp='Finder'.*title='NewSheep Exchange'/
            .test(fs.readFileSync(activeLog, "utf8").slice(openStart)), {
            timeout: 10_000,
            interval: 100,
            timeoutMsg: "Finder has not yet published NewSheep Exchange",
          });
          finderOpenedExchange = true;
        } catch {
          // Match the dedicated packaged Exchange driver: while automount is
          // still settling, clear only Finder's partial selection and retry the
          // same semantic name. Do not click a guessed/persisted desktop slot.
          if (attempt === 2) break;
          await readFinderContext(nativeDump, "Desktop");
          await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.escape]);
          await browser.pause(1_000);
        }
      }
      if (!finderOpenedExchange) {
        throw new Error("Finder did not publish NewSheep Exchange after three semantic attempts");
      }
      const openTrace = fs.readFileSync(activeLog, "utf8").slice(openStart);
      if (!translatedKeyWasPaired(openTrace, "37") || !translatedKeyWasPaired(openTrace, "1f")) {
        throw new Error("Finder volume Open did not reach the selected guest input transport");
      }
      let exchangeWindowRegionDistance = 0;
      await browser.waitUntil(async () => {
        exchangeWindowRegionDistance = guestRegionRms(
          desktopWindowRegion,
          await sampleGuestRegion(vmId, exchangeWindowBox),
        );
        return exchangeWindowRegionDistance >= 15;
      }, {
        timeout: 20_000,
        interval: 250,
        timeoutMsg: "The guest-published Exchange window did not become visibly open",
      });

      // The fixture contains one 64 MiB file imported through SheepStation's
      // stopped-only Exchange API. Select its exact name in the now-frontmost
      // volume and ask Finder to Duplicate. Unlike the short mount/cache bursts,
      // this bounded guest copy performs enough real slave reads and writes for
      // the success-counter sampler and visible snap-to-accent pulse to observe.
      const copyContext = await readFinderContext(nativeDump, "NewSheep Exchange");
      await typeGuestText(vmId, "ns570-exchange-activity.bin");
      await browser.pause(2_000);
      await browser.saveScreenshot(path.join(artifacts, "webview-console-exchange-before-copy.png"));
      let exchangeEventsBeforeCopy = 0;
      let exchangeAccentEventsBeforeCopy = 0;
      await browser.waitUntil(async () => {
        const baseline = await browser.execute(() => {
          const indicator = document.querySelector<HTMLElement>('[data-device-activity="exchange"]');
          return {
            events: Number(indicator?.dataset.activityEvents || "0"),
            accentEvents: Number(indicator?.dataset.activityAccentEvents || "0"),
            label: indicator?.querySelector<HTMLElement>("[data-activity-label]")?.textContent || "",
            active: Boolean(indicator?.classList.contains("console-device-status--active")),
          };
        });
        exchangeEventsBeforeCopy = baseline.events;
        exchangeAccentEventsBeforeCopy = baseline.accentEvents;
        return baseline.label === "Idle" && !baseline.active;
      }, {
        timeout: 30_000,
        interval: 25,
        timeoutMsg: "Exchange Disk did not settle before the measured Finder copy",
      });
      const readConsoleStats = async () => browser.execute(async (id) => String(await (
        window as typeof window & {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
        }
      ).__TAURI_INTERNALS__.invoke("rpc_get_stats", { id })), vmId);
      const exchangeStat = (stats: string, key: "exchange_reads" | "exchange_writes") =>
        Number(stats.match(new RegExp(`(?:^| )${key}=(\\d+)`))?.[1]);
      // Finish both owner reads before taking the counter and timing baselines.
      await readFinderContext(nativeDump, "NewSheep Exchange", copyContext);
      const exchangeStatsBeforeCopy = await readConsoleStats();
      const duplicateCommandStartedAt = Date.now();
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x02]);
      const duplicateCommandRoundTripMs = Date.now() - duplicateCommandStartedAt;
      let exchangeActivityEvidence = {
        events: 0,
        accentEvents: 0,
        label: "",
        active: false,
        activeColor: "",
        accentColor: "",
        lastOperation: "",
        lastAccentColor: "",
      };
      try {
        await browser.waitUntil(async () => {
          exchangeActivityEvidence = await browser.execute(() => {
            const indicator = document.querySelector<HTMLElement>('[data-device-activity="exchange"]');
            const icon = indicator?.querySelector<HTMLElement>(".console-device-status__icon");
            const probe = document.createElement("span");
            probe.style.color = "var(--ss-accent)";
            document.body.appendChild(probe);
            const result = {
              events: Number(indicator?.dataset.activityEvents || "0"),
              accentEvents: Number(indicator?.dataset.activityAccentEvents || "0"),
              label: indicator?.querySelector<HTMLElement>("[data-activity-label]")?.textContent || "",
              active: Boolean(indicator?.classList.contains("console-device-status--active")),
              activeColor: icon ? getComputedStyle(icon).color : "",
              accentColor: getComputedStyle(probe).color,
              lastOperation: indicator?.dataset.activityLastOperation || "",
              lastAccentColor: indicator?.dataset.activityLastAccentColor || "",
            };
            probe.remove();
            return result;
          });
          return exchangeActivityEvidence.events > exchangeEventsBeforeCopy
            && exchangeActivityEvidence.accentEvents > exchangeAccentEventsBeforeCopy
            && ["Reading", "Writing"].includes(exchangeActivityEvidence.lastOperation)
            && exchangeActivityEvidence.lastAccentColor === exchangeActivityEvidence.accentColor;
        }, {
          timeout: 30_000,
          interval: 100,
          timeoutMsg: "Finder's Exchange file copy did not light the successful-sector indicator",
        });
      } catch (error) {
        const exchangeStatsAfterCopy = await readConsoleStats().catch((statsError) => String(statsError));
        fs.writeFileSync(path.join(artifacts, "console-exchange-activity-failure.json"), `${JSON.stringify({
          vmId,
          exchangeDisk,
          exchangeEventsBeforeCopy,
          exchangeAccentEventsBeforeCopy,
          exchangeActivityEvidence,
          exchangeStatsBeforeCopy,
          exchangeStatsAfterCopy,
          duplicateCommandRoundTripMs,
        }, null, 2)}\n`);
        throw error;
      }
      const exchangeStatsAfterCopy = await readConsoleStats();
      if (exchangeStat(exchangeStatsAfterCopy, "exchange_reads") <= exchangeStat(exchangeStatsBeforeCopy, "exchange_reads")
        || exchangeStat(exchangeStatsAfterCopy, "exchange_writes") <= exchangeStat(exchangeStatsBeforeCopy, "exchange_writes")) {
        throw new Error("Finder Duplicate did not advance both live Exchange RPC success counters");
      }
      await browser.waitUntil(async () => {
        const trace = fs.readFileSync(activeLog, "utf8").slice(interactionLogStart);
        const mouseDown = trace.match(/(?:SDL|ADB|RPC|VNC) mouse down .*mac=0/g)?.length ?? 0;
        const mouseUp = trace.match(/(?:SDL|ADB|RPC|VNC) mouse up .*mac=0/g)?.length ?? 0;
        return translatedKeyWasPaired(trace, "02") && mouseDown >= 1 && mouseUp >= 1;
      }, {
        timeout: 10_000,
        interval: 100,
        timeoutMsg: "Finder focus click + Duplicate did not reach the selected guest input transport",
      });

      let exchangeIdleEvidence = { events: 0, label: "", active: true, idleColor: "", dimColor: "" };
      let idleStableEvents = -1;
      let idleStableSamples = 0;
      await browser.waitUntil(async () => {
        exchangeIdleEvidence = await browser.execute(() => {
          const indicator = document.querySelector<HTMLElement>('[data-device-activity="exchange"]');
          const icon = indicator?.querySelector<HTMLElement>(".console-device-status__icon");
          const probe = document.createElement("span");
          probe.style.color = "var(--ss-text-dim)";
          document.body.appendChild(probe);
          const result = {
            events: Number(indicator?.dataset.activityEvents || "0"),
            label: indicator?.querySelector<HTMLElement>("[data-activity-label]")?.textContent || "",
            active: Boolean(indicator?.classList.contains("console-device-status--active")),
            idleColor: icon ? getComputedStyle(icon).color : "",
            dimColor: getComputedStyle(probe).color,
          };
          probe.remove();
          return result;
        });
        const idle = exchangeIdleEvidence.label === "Idle"
          && !exchangeIdleEvidence.active
          && exchangeIdleEvidence.idleColor === exchangeIdleEvidence.dimColor;
        idleStableSamples = idle && exchangeIdleEvidence.events === idleStableEvents
          ? idleStableSamples + 1
          : idle ? 1 : 0;
        idleStableEvents = exchangeIdleEvidence.events;
        // One unchanged 250 ms sample can occur between copy bursts. Require
        // two seconds with no new success-counter event before shutdown so the
        // harness does not interrupt the workload it uses as evidence.
        return idleStableSamples >= 20;
      }, {
        timeout: 60_000,
        interval: 100,
        timeoutMsg: "Exchange Disk activity indicator did not return to idle after Finder copy",
      });
      expect(exchangeIdleEvidence.idleColor).not.toBe(exchangeActivityEvidence.activeColor);
      await browser.saveScreenshot(path.join(artifacts, "webview-console-exchange-open.png"));
      fs.writeFileSync(path.join(artifacts, "console-exchange-activity.json"), `${JSON.stringify({
        vmId,
        exchangeDisk,
        finderOpenedExchange,
        exchangeWindowRegionDistance,
        guestWorkload: "Finder Duplicate command on ns570-exchange-activity.bin",
        guestInputConsumerVerified: true,
        exchangeActivityEventsBeforeCopy: exchangeEventsBeforeCopy,
        exchangeActivityEventsAtPulse: exchangeActivityEvidence.events,
        exchangeActivityEventsAfterCopy: exchangeIdleEvidence.events,
        exchangeAccentEventsBeforeCopy,
        exchangeAccentEventsAfterCopy: exchangeActivityEvidence.accentEvents,
        duplicateCommandRoundTripMs,
        observedOperation: exchangeActivityEvidence.lastOperation,
        exchangeActivityActiveColor: exchangeActivityEvidence.lastAccentColor,
        exchangeActivityAccentColor: exchangeActivityEvidence.accentColor,
        exchangeActivityReturnedIdle: true,
        exchangeActivityIdleColor: exchangeIdleEvidence.idleColor,
        exchangeActivityDimColor: exchangeIdleEvidence.dimColor,
      }, null, 2)}\n`);
    }

    if (phase === "console-optical") {
      const iso = fs.realpathSync(path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_ISO!));
      const sourceChecksum = spawnSync("shasum", ["-a", "256", iso], { encoding: "utf8" }).stdout.split(/\s+/)[0];
      const emptyDriveGuest = await sampleGuestCanvas(vmId);
      const mountGuestLogStart = fs.readFileSync(activeLog, "utf8").length;
      const insertMarkersBefore = (fs.readFileSync(activeLog, "utf8").match(/\[ATAPI-MEDIA\] inserted/g) || []).length;
      const picker = await browser.tauri.mock("plugin:dialog|open");
      await picker.mockResolvedValue(iso);
      await latchToasts();
      await freshClick('.sdl3-running-panel button[data-action="insert-runtime-optical"]');
      // Native picker mocking can leave WebDriver focus unsettled; reassert main's
      // running Mac panel before reading its toast or admitting guest-pixel evidence.
      await focusLibraryRunningPanel(vmId);
      // #3686: since #1003 the picked file goes through stageAndInsert(): `stage_software`
      // copies it into the content-addressed staged cache, then `insert_runtime_optical` inserts
      // THAT copy. Success is the toast `Inserted "<title>" -- look for it on the Mac's desktop.`
      // (5 s, so latchToasts() records it); failure is reportError()'s #error-modal, never a
      // toast. The durable result is the profile naming a staged copy whose bytes equal the ISO,
      // and the emulator's insert acknowledgement. The 120 s bound covers a cold stage of the
      // 671 MB 9.2.2 ISO (hash for the cache key, then copy) on a loaded host; a cache hit is
      // near-instant. The old 10 s wait for "Disc inserted" named a toast nothing emits any more.
      const discTitle = volumeNameFor(titleFromFileName(path.basename(iso)));
      let insertToastSeen = "";
      let insertError = "";
      let stagedMedia = "";
      await browser.waitUntil(async () => {
        const toasts = await latchedToasts();
        if (toasts.includes("Inserted \"")) insertToastSeen = toasts;
        insertError = await browser.execute(() => document.querySelector("#error-modal")?.textContent || "");
        if (insertError) return true;
        const profile = readManifest(library)[0];
        stagedMedia = typeof profile.runtime_optical_media === "string" ? profile.runtime_optical_media : "";
        return Boolean(insertToastSeen) && stagedMedia !== ""
          && (fs.readFileSync(activeLog, "utf8").match(/\[ATAPI-MEDIA\] inserted/g) || []).length > insertMarkersBefore;
      }, {
        timeout: 120_000,
        interval: 100,
        timeoutMsg: "Console Insert Software did not stage, persist and reach the ATAPI consumer",
      });
      expect(insertError).toBe("");
      expect(insertToastSeen).toContain(`Inserted "${discTitle}"`);
      // Prove a STAGED COPY was inserted, not the picked ISO itself: `sheep stage` writes
      // `<sha256 content key>.img` into the app's `staged/` cache (src-tauri main.rs
      // staged_cache_dir(): the library's parent + "staged"; sheeplib/software_stage.py stage()).
      // Inserting the original path would satisfy the byte comparison alone. This does NOT pin
      // which library parent the cache sits under, only that it is a `staged` cache entry.
      const stagedReal = fs.realpathSync(stagedMedia);
      const stagedCopyInserted = stagedReal !== iso
        && path.basename(path.dirname(stagedReal)) === "staged"
        && /^[0-9a-f]{64}\.img$/.test(path.basename(stagedReal));
      expect({ stagedMedia: stagedReal, iso, stagedCopyInserted }).toEqual(
        { stagedMedia: stagedReal, iso, stagedCopyInserted: true });
      // Hashing the staged CD can outlast the entire 750 ms read pulse.
      // Observe the live indicator first, then verify the same staged path
      // before navigating Finder or issuing any eject.
      let opticalActivityEvidence = { events: 0, label: "", active: false, activeColor: "", accentColor: "" };
      await browser.waitUntil(async () => {
        opticalActivityEvidence = await browser.execute(() => {
          const indicator = document.querySelector<HTMLElement>('[data-device-activity="optical"]');
          const icon = indicator?.querySelector<HTMLElement>(".console-device-status__icon");
          const probe = document.createElement("span");
          probe.style.color = "var(--ss-accent)";
          document.body.appendChild(probe);
          const result = {
            events: Number(indicator?.dataset.activityEvents || "0"),
            label: indicator?.querySelector<HTMLElement>("[data-activity-label]")?.textContent || "",
            active: Boolean(indicator?.classList.contains("console-device-status--active")),
            activeColor: icon ? getComputedStyle(icon).color : "",
            accentColor: getComputedStyle(probe).color,
          };
          probe.remove();
          return result;
        });
        return opticalActivityEvidence.events > 0
          && opticalActivityEvidence.label === "Reading"
          && opticalActivityEvidence.active
          // Admit only the exact computed accent endpoint. The icon snaps
          // instead of tweening so a short counter-owned pulse cannot spend
          // its visible lifetime near the gray transition origin.
          && opticalActivityEvidence.activeColor === opticalActivityEvidence.accentColor;
      }, {
        // The product samples cumulative successful-block counters at 4 Hz and
        // holds a counter-created pulse for at least 750 ms. Poll faster than
        // that bounded UI lifetime; the counter event prevents a transient
        // class from being mistaken for unrelated animation.
        timeout: 60_000,
        interval: 25,
        timeoutMsg: "Successful live-disc reads did not light the Console optical indicator",
      });
      // WHY one snapshot: the active state has a bounded 750 ms minimum, not an
      // acknowledgement handshake with the harness. A later WebDriver round
      // trip can correctly observe Idle and must not rewrite that real pulse as
      // a color failure; class, label, count, and colors are captured together.
      expect(opticalActivityEvidence.activeColor).toBe(opticalActivityEvidence.accentColor);
      const stagedChecksum = spawnSync("shasum", ["-a", "256", stagedReal], { encoding: "utf8" }).stdout.split(/\s+/)[0];
      expect(stagedChecksum).toBe(sourceChecksum);
      await waitForGuestPixels(vmId, 45_000);
      await expect($('[data-device-activity="optical"]')).toHaveText(expect.stringContaining(discTitle));
      // The picker is one-shot scaffolding. Leaving it registered makes the
      // Tauri service propagate a stale mock while the Console is destroyed at
      // graceful shutdown, which can fail the harness after the product action
      // has already succeeded.
      await browser.tauri.restoreAllMocks();
      await browser.waitUntil(async () => {
        const guestAfterInsert = fs.readFileSync(activeLog, "utf8").slice(mountGuestLogStart);
        return /\[APP\] frontApp='Finder'.*title='Mac OS 9\.2\.2'/.test(guestAfterInsert);
      }, {
        // Mac OS polls an already-empty removable drive asynchronously; the emulator's insert
        // acknowledgement and read counter are earlier boundaries. Finder naming this exact
        // volume proves the guest consumed the media without assuming where its desktop icon is.
        timeout: 60_000,
        interval: 500,
        timeoutMsg: "Finder did not mount the runtime optical volume",
      });
      let opticalIdleEvidence = { label: "", active: true, idleColor: "", dimColor: "" };
      await browser.waitUntil(async () => {
        opticalIdleEvidence = await browser.execute(() => {
          const indicator = document.querySelector<HTMLElement>('[data-device-activity="optical"]');
          const icon = indicator?.querySelector<HTMLElement>(".console-device-status__icon");
          const probe = document.createElement("span");
          probe.style.color = "var(--ss-text-dim)";
          document.body.appendChild(probe);
          const result = {
            label: indicator?.querySelector<HTMLElement>("[data-activity-label]")?.textContent || "",
            active: Boolean(indicator?.classList.contains("console-device-status--active")),
            idleColor: icon ? getComputedStyle(icon).color : "",
            dimColor: getComputedStyle(probe).color,
          };
          probe.remove();
          return result;
        });
        return opticalIdleEvidence.label === "Idle"
          && !opticalIdleEvidence.active
          && opticalIdleEvidence.idleColor === opticalIdleEvidence.dimColor;
      }, {
        timeout: 10_000,
        interval: 25,
        timeoutMsg: "Optical activity indicator did not return to idle after the observed reads",
      });
      expect(opticalIdleEvidence.idleColor).not.toBe(opticalActivityEvidence.activeColor);

      // Finder can auto-open inserted media. Close that guest-owned window (a
      // no-op when auto-open is disabled), then measure the mounted desktop so
      // the following select + Command-O—not insertion itself—must create the use
      // response admitted by this gate.
      const interactionTraceStart = fs.readFileSync(activeLog, "utf8").length;
      const focusPoint = await moveGuestPointer(vmId, 450, 450);
      await clickGuestCoordinate(vmId, focusPoint.x, focusPoint.y);
      const initialCloseGuestLogStart = fs.readFileSync(activeLog, "utf8").length;
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x0d]);
      await browser.waitUntil(async () => {
        const trace = fs.readFileSync(activeLog, "utf8").slice(interactionTraceStart);
        const guestAfterInitialClose = fs.readFileSync(activeLog, "utf8").slice(initialCloseGuestLogStart);
        return translatedKeyWasPaired(trace, "37")
          && translatedKeyWasPaired(trace, "0d")
          && /\[APP\] frontApp='Finder'.*title='Desktop'/.test(guestAfterInitialClose);
      }, {
        timeout: 10_000,
        interval: 100,
        timeoutMsg: "Initial Command-W did not reach the guest and return Finder to Desktop",
      });
      await browser.pause(750);
      let mountedGuest = await sampleGuestCanvas(vmId);
      await browser.waitUntil(async () => {
        const current = await sampleGuestCanvas(vmId);
        const stable = guestSampleDifference(mountedGuest, current) < 0.0005;
        mountedGuest = current;
        return stable;
      }, {
        timeout: 5_000,
        interval: 250,
        timeoutMsg: "Mounted Finder desktop did not settle before guest-use input",
      });

      // Select by Finder's semantic name, not a remembered desktop slot. Icon positions are
      // guest-owned persistent state and differ across equally valid installed disks. A coordinate
      // click made this named runner fail before Command-O even though the disc was mounted and
      // readable.
      const openGuestLogStart = await openFromFinder(vmId, nativeDump, "optical", async () => {
        await typeGuestText(vmId, "Mac OS 9.2.2");
        await browser.pause(750); // Finder type-to-select pacing
      }, activeLog);
      await browser.waitUntil(async () => {
        const trace = fs.readFileSync(activeLog, "utf8").slice(openGuestLogStart);
        const guestAfterOpen = trace;
        return translatedKeyWasPaired(trace, "37")
          && translatedKeyWasPaired(trace, "1f")
          && /\[APP\] frontApp='Finder'.*title='Mac OS 9\.2\.2'/.test(guestAfterOpen);
      }, {
        timeout: 10_000,
        interval: 100,
        timeoutMsg: "Finder Command-O did not reach input and publish the mounted-volume window",
      });
      // The exact Finder title is the semantic Open result. Retain a settled frame delta as
      // diagnostic evidence, but do not gate on its whole-frame percentage: the same fixed-size
      // Finder window occupies radically different fractions of 640x480 and 1152x900 desktops.
      await browser.pause(750);
      const openedGuest = await sampleGuestCanvas(vmId);
      const openedGuestChangedFraction = guestSampleDifference(mountedGuest, openedGuest);
      await browser.saveScreenshot(path.join(artifacts, "webview-console-optical-mounted.png"));
      const closeGuestLogStart = fs.readFileSync(activeLog, "utf8").length;
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x0d]); // Finder Command-W closes the installer window.
      let closedGuestRestoration = 0;
      let closedGuestChangedFraction = 0;
      await browser.waitUntil(async () => {
        const guestAfterClose = fs.readFileSync(activeLog, "utf8").slice(closeGuestLogStart);
        return /\[APP\] frontApp='Finder'.*title='Desktop'/.test(guestAfterClose);
      }, {
        timeout: 20_000,
        interval: 250,
        timeoutMsg: "Command-W did not return Finder to Desktop",
      });
      // Selection/cursor repaint means the later desktop is not required to equal the earlier one.
      // Measure both ratios for evidence after the exact semantic transition has settled.
      await browser.pause(750);
      const closedGuest = await sampleGuestCanvas(vmId);
      closedGuestRestoration = guestSampleRestoration(mountedGuest, openedGuest, closedGuest);
      closedGuestChangedFraction = guestSampleDifference(openedGuest, closedGuest);

      // Closing a Finder window can leave its desktop icon selected. Clear that state on measured
      // blank desktop, then select the mounted volume by name. As with Open above, Command-E's
      // guest-first removal is the semantic proof; a remembered icon coordinate is not.
      const blankPoint = await moveGuestPointer(vmId, 450, 450);
      await clickGuestCoordinate(vmId, blankPoint.x, blankPoint.y);
      const ejectContext = await readFinderContext(nativeDump, "Desktop");
      await typeGuestText(vmId, "Mac OS 9.2.2");
      await browser.pause(750);
      await readFinderContext(nativeDump, "Desktop", ejectContext);
      const ejectMarkersBefore = (fs.readFileSync(activeLog, "utf8").match(/\[ATAPI-MEDIA\] ejected/g) || []).length;
      let guestEjectToastSeen = "";
      await latchToasts();
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x0e]); // Guest owns mounted-volume teardown first.
      await browser.waitUntil(async () => {
        const trace = fs.readFileSync(activeLog, "utf8").slice(interactionTraceStart);
        const mouseDown = trace.match(/(?:SDL|ADB|RPC|VNC) mouse down .*mac=0/g)?.length ?? 0;
        const mouseUp = trace.match(/(?:SDL|ADB|RPC|VNC) mouse up .*mac=0/g)?.length ?? 0;
        return translatedKeyWasPaired(trace, "37")
          && translatedKeyWasPaired(trace, "0d")
          && translatedKeyWasPaired(trace, "0e")
          && translatedKeyWasPaired(trace, "1f")
          && mouseDown >= 2
          && mouseUp >= 2;
      }, {
        timeout: 5_000,
        interval: 100,
        timeoutMsg: "Console optical focus clicks and Command-W/E did not reach the selected guest input transport",
      });
      // Cursor/selection pixels occupy the same slot as the removable icon.
      // Move to measured blank desktop before asking whether Finder removed
      // the volume, matching #513's canonical guest-first eject observable.
      await moveGuestPointer(vmId, 450, 450);
      let ejectedGuestRestoration = 0;
      await browser.waitUntil(async () => {
        ejectedGuestRestoration = guestSampleRestoration(
          emptyDriveGuest, mountedGuest, await sampleGuestCanvas(vmId),
        );
        return ejectedGuestRestoration >= 0.7;
      }, {
        // Finder owns icon placement and can move it across resolutions. Compare the whole desktop
        // before mount, after mount, and after Command-E; 70% is the established cleanup threshold
        // used by this suite and tolerates cursor/selection repaint without naming an icon slot.
        timeout: 20_000,
        interval: 500,
        timeoutMsg: "Finder retained the optical icon after guest-first Eject",
      });

      // #3686: since #1003 the Console releases the host side ITSELF when its stats poll sees
      // the guest's eject counter rise (pollConsoleDeviceActivity -> eject_runtime_optical,
      // toast "Disc ejected in Mac OS; released"). The old host Eject click and its
      // window.confirm spy described the pre-#1003 flow; Eject is now a "Force the Disc Out?"
      // escape hatch for a stuck disc, not the normal path. The 5 s toast was latched before
      // Command-E, because the Finder restoration wait above can outlast it.
      await browser.waitUntil(async () => {
        const toasts = await latchedToasts();
        if (toasts.includes("Disc ejected in Mac OS; released")) guestEjectToastSeen = toasts;
        const profile = readManifest(library)[0];
        const text = fs.readFileSync(activeLog, "utf8");
        return Boolean(guestEjectToastSeen) && profile.runtime_optical_media == null
          && (text.match(/\[ATAPI-MEDIA\] ejected/g) || []).length > ejectMarkersBefore;
      }, {
        timeout: 20_000,
        interval: 100,
        timeoutMsg: "Console did not release the guest-ejected disc, clear retained media and reach the ATAPI consumer",
      });
      await expect($('[data-device-activity="optical"]')).toHaveText(expect.stringContaining("No disc inserted"));
      const finalChecksum = spawnSync("shasum", ["-a", "256", iso], { encoding: "utf8" }).stdout.split(/\s+/)[0];
      expect(finalChecksum).toBe(sourceChecksum);
      fs.writeFileSync(path.join(artifacts, "console-optical.json"), `${JSON.stringify({
        vmId,
        iso,
        sourceChecksum,
        sourceUnchanged: true,
        stagedMedia,
        stagedChecksum,
        consoleInsertPersistedStagedCopy: stagedCopyInserted && stagedChecksum === sourceChecksum,
        emulatorInsertAcknowledged: true,
        finderMountedDisc: true,
        opticalActivityEvents: opticalActivityEvidence.events,
        opticalActivityActiveColor: opticalActivityEvidence.activeColor,
        opticalActivityAccentColor: opticalActivityEvidence.accentColor,
        opticalActivityReturnedIdle: true,
        opticalActivityIdleColor: opticalIdleEvidence.idleColor,
        opticalActivityDimColor: opticalIdleEvidence.dimColor,
        finderNamedMountedVolume: true,
        guestUseVisibleChangedFraction: openedGuestChangedFraction,
        guestUseCloseChangedFraction: closedGuestChangedFraction,
        guestUseCloseRestoration: closedGuestRestoration,
        guestInputConsumerVerified: true,
        finderCommandEIssuedBeforeHostDetach: true,
        guestFirstEjectRestoredDesktop: true,
        ejectedGuestRestoration,
        hostReleasedOnGuestEject: true,
        hostReconciliationClearedProfile: true,
        emulatorEjectAcknowledged: true,
      }, null, 2)}\n`);

      // #3692: host Force Eject escape hatch while running (re-insert -> Cancel -> Confirm Force Eject).
      // Keep the primary guest-first eject leg above untouched; this exercises the separate fallback path.
      const countAtapiMarkers = (kind: "inserted" | "ejected") =>
        (fs.readFileSync(activeLog, "utf8").match(new RegExp(`\\[ATAPI-MEDIA\\] ${kind}`, "g")) || []).length;
      const reinsertMarkersBefore = countAtapiMarkers("inserted");
      const reinsertPicker = await browser.tauri.mock("plugin:dialog|open");
      await reinsertPicker.mockResolvedValue(iso);
      await latchToasts();
      await freshClick('.sdl3-running-panel button[data-action="insert-runtime-optical"]');
      await focusLibraryRunningPanel(vmId);
      let reinsertToastSeen = "";
      let reinsertError = "";
      let reinsertMedia = "";
      await browser.waitUntil(async () => {
        const toasts = await latchedToasts();
        if (toasts.includes("Inserted \"")) reinsertToastSeen = toasts;
        reinsertError = await browser.execute(() => document.querySelector("#error-modal")?.textContent || "");
        if (reinsertError) return true;
        const profile = readManifest(library)[0];
        reinsertMedia = typeof profile.runtime_optical_media === "string" ? profile.runtime_optical_media : "";
        const busy = await $("#storage-busy").isExisting();
        const opticalText = await browser.execute(() =>
          document.querySelector('[data-device-activity="optical"]')?.textContent || "");
        return Boolean(reinsertToastSeen)
          && reinsertMedia !== ""
          && countAtapiMarkers("inserted") > reinsertMarkersBefore
          && !busy
          && !opticalText.includes("No disc inserted")
          && opticalText.includes(discTitle);
      }, {
        timeout: 30_000,
        interval: 100,
        timeoutMsg: "Console optical re-insert did not persist staged copy, reach ATAPI consumer, and update Console UI",
      });
      expect(reinsertError).toBe("");
      expect(reinsertToastSeen).toContain(`Inserted "${discTitle}"`);
      expect(reinsertMedia).toBe(stagedMedia);
      const reinsertOpticalText = await freshText('[data-device-activity="optical"]');
      expect(reinsertOpticalText).toContain(discTitle);
      expect(reinsertOpticalText).not.toContain("No disc inserted");
      await browser.tauri.restoreAllMocks();

      // Cancel path: dialog opens with expected prompt and Cancel preserves the inserted disc.
      const ejectMarkersBeforeForceCancel = countAtapiMarkers("ejected");
      await freshClick('.sdl3-running-panel button[data-action="eject-runtime-optical"]');
      await waitForFreshDisplayed("#force-eject-confirm");
      expect(await freshText("#force-eject-confirm-title")).toContain("Force the Disc Out?");
      expect(await freshText('#force-eject-confirm [data-modal="confirm"]')).toContain("Force Eject");
      expect(await freshText("#force-eject-confirm")).toContain("Command-Y");
      await expect($('#force-eject-confirm [data-modal="cancel"]')).toBeFocused();
      await freshClick('#force-eject-confirm [data-modal="cancel"]');
      await $("#force-eject-confirm").waitForDisplayed({ reverse: true });
      await browser.pause(250);
      expect(await $("#force-eject-confirm").isExisting()).toBe(false);
      expect(readManifest(library)[0].runtime_optical_media).toBe(stagedMedia);
      expect(countAtapiMarkers("ejected")).toBe(ejectMarkersBeforeForceCancel);
      const afterForceCancelOpticalText = await freshText('[data-device-activity="optical"]');
      expect(afterForceCancelOpticalText).toContain(discTitle);
      expect(afterForceCancelOpticalText).not.toContain("No disc inserted");

      // Confirm Force Eject path: wait out any earlier guest-eject toast before latching so
      // "Disc ejected" can only be satisfied by Force Eject itself.
      await browser.waitUntil(async () => !(await browser.execute(() =>
        [...document.querySelectorAll("#toast-container .toast")]
          .some((node) => (node.textContent || "").includes("Disc ejected")),
      )), {
        timeout: 6_000,
        interval: 100,
        timeoutMsg: "Prior guest-eject toast did not clear before Force Eject",
      });
      await latchToasts();
      expect(await latchedToasts()).not.toContain("Disc ejected");
      const ejectMarkersBeforeForceEject = countAtapiMarkers("ejected");
      await freshClick('.sdl3-running-panel button[data-action="eject-runtime-optical"]');
      await waitForFreshDisplayed("#force-eject-confirm");
      await freshClick('#force-eject-confirm [data-modal="confirm"]');
      await $("#force-eject-confirm").waitForDisplayed({ reverse: true });
      let forceEjectToastSeen = "";
      let forceEjectToastLines: string[] = [];
      let ejectMarkersAfterForceEject = ejectMarkersBeforeForceEject;
      await browser.waitUntil(async () => {
        forceEjectToastSeen = await latchedToasts();
        forceEjectToastLines = await latchedToastLines();
        const profile = readManifest(library)[0];
        ejectMarkersAfterForceEject = countAtapiMarkers("ejected");
        const opticalText = await browser.execute(() =>
          document.querySelector('[data-device-activity="optical"]')?.textContent || "");
        return forceEjectToastLines.includes("Disc ejected")
          && profile.runtime_optical_media == null
          && ejectMarkersAfterForceEject > ejectMarkersBeforeForceEject
          && opticalText.includes("No disc inserted");
      }, {
        timeout: 20_000,
        interval: 100,
        timeoutMsg: "Console Force Eject did not clear retained media, reach ATAPI eject, update Console label, and show Disc ejected toast",
      });
      expect(forceEjectToastSeen).toContain("Disc ejected");
      expect(forceEjectToastLines).toContain("Disc ejected");
      expect(forceEjectToastSeen).not.toContain("Disc ejected in Mac OS; released");
      expect(readManifest(library)[0].runtime_optical_media ?? null).toBeNull();
      expect(ejectMarkersAfterForceEject).toBeGreaterThan(ejectMarkersBeforeForceEject);
      expect(await freshText('[data-device-activity="optical"]')).toContain("No disc inserted");

      mergeConsoleOpticalEvidence(artifacts, {
        forceEjectReinsertStagedCopy: reinsertMedia === stagedMedia,
        forceEjectCancelDialogShown: true,
        forceEjectCancelKeptDisc: true,
        forceEjectConfirmedClearedProfile: true,
        forceEjectConfirmedEmulatorEjected: true,
        forceEjectConfirmedConsoleEmpty: true,
        forceEjectConfirmedToastShown: true,
        forceEjectToastText: "Disc ejected",
        forceEjectEjectedMarkersBefore: ejectMarkersBeforeForceEject,
        forceEjectEjectedMarkersAfter: ejectMarkersAfterForceEject,
      });
    }
    if (phase === "console-lifecycle") {
      const firstBootLog = activeLog;
      await recordNativeService(firstBootLog, "before-restart");
      const consoleHandle = await browser.getWindowHandle();
      const restartMarker = "[BOOT] host restart requested — ADB Power key down";
      const resetMarker = /\[(?:CUDA|PMU)\] authentic guest RESET acknowledged/;
      const restartMarkersBefore = (fs.readFileSync(firstBootLog, "utf8").match(
        /\[BOOT\] host restart requested — ADB Power key down/g,
      ) || []).length;

      await freshClick('button[data-action="console-power"]');
      await waitForFreshDisplayed("#console-power-modal");
      await freshClick('button[data-power-decision="restart"]');
      await $("#console-power-modal").waitForDisplayed({ reverse: true });

      // WHY qualify the producer before waiting on SheepShaver: the modal
      // closes as soon as a choice is made, while the async Tauri command can
      // still fail its exact leased-emulator identity check. Requiring the
      // success toast keeps a UI/Rust refusal distinct from a signal that the
      // emulator accepted but did not consume at its guest-idle boundary.
      let restartToastText = "";
      await browser.waitUntil(async () => {
        restartToastText = await browser.execute(() => [...document.querySelectorAll("#toast-container .toast")]
          .map((toast) => toast.textContent || "").join("\n"));
        return restartToastText.includes("Restart requested") ||
          restartToastText.includes("Could not apply the power action");
      }, {
        timeout: 5_000,
        interval: 50,
        timeoutMsg: "Console Restart did not report its supervisor request result",
      });
      expect(restartToastText).toContain("Restart requested");

      // WHY split these waits: accepting the click or publishing another log is
      // not proof that Classic Mac OS consumed Restart. The run must first record
      // the real Power-key consumer, Cuda RESET, and authentic same-PID reset/rebind.
      await browser.waitUntil(async () => (fs.readFileSync(firstBootLog, "utf8").match(
        /\[BOOT\] host restart requested — ADB Power key down/g,
      ) || []).length > restartMarkersBefore, {
        timeout: 15_000,
        interval: 100,
        timeoutMsg: "Console Restart did not reach SheepShaver's ADB Power-key consumer",
      });

      const samePidMarker = "[RESTART] machine reset/rebind complete";
      await browser.waitUntil(async () => {
        const text = fs.readFileSync(firstBootLog, "utf8");
        return resetMarker.test(text) && text.includes(samePidMarker);
      }, {
        timeout: 90_000,
        interval: 250,
        timeoutMsg: "Console Restart did not complete authentic Cuda RESET and same-pid reset/rebind",
      });

      // In same-pid restart, the same boot.log is appended across generations.
      // Wait for generation 2 desktop settled and ensure [SYSV] appears in Gen 2.
      await browser.waitUntil(async () => {
        const text = fs.readFileSync(firstBootLog, "utf8");
        const readies = (text.match(/\[READY\] desktop settled/g) || []).length;
        const postResetText = text.split(samePidMarker).slice(1).join(samePidMarker);
        return postResetText.includes(`[SYSV] osVersion=0x${guest.sysv}`) && readies >= 2;
      }, {
        timeout: 180_000,
        interval: 250,
        timeoutMsg: `Same-pid restarted guest did not return to ${guest.name} settled Finder`,
      });

      // The supervised Library running Mac panel and SDL3 console transport must survive restart.
      expect(await browser.getWindowHandle()).toBe(consoleHandle);
      expect(await browser.getWindowHandles()).toContain(consoleHandle);
      await waitForSdl3RunningPanel(vmId);
      await waitForGuestPixels(vmId, 45_000);
      const restartedStats = await readSdl3Stats(vmId);
      expect(restartedStats.presentFrames).toBeGreaterThan(0);
      await recordNativeService(activeLog, "after-restart");
      await browser.saveScreenshot(path.join(artifacts, "webview-console-restarted.png"));
      fs.writeFileSync(path.join(artifacts, "console-lifecycle.json"), `${JSON.stringify({
        vmId,
        consoleHandlePreserved: true,
        firstBootLog,
        restartConsumer: restartMarker,
        authenticReset: resetMarker.source,
        samePidRestart: true,
        samePidRebind: samePidMarker,
        restartedBootLog: activeLog,
        restartedSystemVersion: `0x${guest.sysv}`,
        restartedReady: true,
        transportReconnected: true,
      }, null, 2)}\n`);
    }

    const shutdownMarkersBefore = (fs.readFileSync(activeLog, "utf8").match(
      /\[BOOT\] host shutdown requested — ADB Power key down/g,
    ) || []).length;

    // Graceful close must be consumer-observable at SheepShaver's ADB Power
    // boundary and then complete through the guest-owned shutdown path.
    await requestSdl3CloseModal(vmId);
    await waitForFreshDisplayed("#console-close-modal");
    await freshClick('button[data-close-decision="shutdown"]');
    await browser.waitUntil(async () => !(await $("#console-close-modal").isExisting()), {
      timeout: 10_000,
      timeoutMsg: "Shut Down & Close did not dismiss the close decision modal",
    });
    expect(await browser.getWindowHandles()).toHaveLength(1);
    await focusMacList();
    await browser.waitUntil(async () => fs.existsSync(activeLog) &&
      fs.realpathSync(activeLogLink) === activeLog &&
      (fs.readFileSync(activeLog, "utf8").match(
        /\[BOOT\] host shutdown requested — ADB Power key down/g,
      ) || []).length > shutdownMarkersBefore, {
      timeout: 15_000,
      interval: 100,
      timeoutMsg: "Graceful Console close did not reach SheepShaver's ADB Power-key boundary",
    });
    await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
      timeout: 60_000,
      timeoutMsg: "Guest-owned Console shutdown did not return the VM to stopped state",
    });
    const shutdownText = fs.readFileSync(activeLog, "utf8");
    expect(shutdownText).toContain(shutdownMarker);
    expect(shutdownText).toMatch(POWERDOWN_ACK);
    await browser.waitUntil(async () => managedExitEvidence(activeLog, 0) !== null, {
      timeout: 10_000,
      interval: 100,
      timeoutMsg: "Console shutdown did not retain the exact successful process exit",
    });
    const shutdownExit = managedExitEvidence(activeLog, 0)!;
    fs.writeFileSync(path.join(artifacts, `console-${phase}-shutdown.json`),
      `${JSON.stringify(shutdownExit, null, 2)}\n`);
    if (phase === "console-optical") {
      const opticalStats = [...shutdownText.matchAll(/\[ATAPI-SHARED\].*blocks_read=(\d+)/g)];
      const guestBlocksRead = Number(opticalStats.at(-1)?.[1] || 0);
      if (guestBlocksRead <= 0) throw new Error("Console optical journey produced no successful guest ATAPI block reads");

      // #3692: stopped-Mac path skips #force-eject-confirm in Mac Settings -> CD/DVD.
      const iso = fs.realpathSync(path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_ISO!));
      const discTitle = volumeNameFor(titleFromFileName(path.basename(iso)));
      await freshClick(`button[data-action="settings"][data-id="${vmId}"]`, { what: "Library Mac Settings button" });
      await focusMacSettings(vmId);
      await waitForFreshDisplayed(".console-settings__shell", { timeout: 30_000 });
      await freshClick('button[data-action="switch-section"][data-section="optical"]', { what: "CD/DVD settings section" });
      await waitForFreshDisplayed(".configuration-content--optical");
      await waitForFreshDisplayed('button[data-action="insert-runtime-optical"]');
      expect(await freshText(".configuration-content--optical .file-path")).toContain("No disc inserted");
      expect(await freshEnabled('button[data-action="eject-runtime-optical"]')).toBe(false);

      const stoppedPicker = await browser.tauri.mock("plugin:dialog|open");
      await stoppedPicker.mockResolvedValue(iso);
      await latchToasts();
      await freshClick('button[data-action="insert-runtime-optical"]');
      await focusMacSettings(vmId);
      let stoppedInsertToastSeen = "";
      let stoppedInsertError = "";
      await browser.waitUntil(async () => {
        const toasts = await latchedToasts();
        if (toasts.includes("Inserted \"")) stoppedInsertToastSeen = toasts;
        stoppedInsertError = await browser.execute(() => document.querySelector("#error-modal")?.textContent || "");
        if (stoppedInsertError) return true;
        const profile = readManifest(library)[0];
        const hasMedia = typeof profile.runtime_optical_media === "string" && profile.runtime_optical_media !== "";
        const busy = await $("#storage-busy").isExisting();
        const ejectReady = await freshEnabled('button[data-action="eject-runtime-optical"]').catch(() => false);
        const labelText = await freshText(".configuration-content--optical .file-path").catch(() => "");
        return Boolean(stoppedInsertToastSeen) && hasMedia && !busy && ejectReady && labelText.includes(discTitle);
      }, {
        timeout: 30_000,
        interval: 100,
        timeoutMsg: "Stopped Mac Settings Insert Disc did not persist media and enable Eject Disc",
      });
      expect(stoppedInsertError).toBe("");
      expect(stoppedInsertToastSeen).toContain(`Inserted "${discTitle}"`);
      await browser.tauri.restoreAllMocks();

      await browser.execute(() => {
        const w = window as typeof window & {
          __nsForceEjectConfirmSeen?: number;
          __nsForceEjectConfirmObserver?: MutationObserver;
        };
        w.__nsForceEjectConfirmSeen = document.getElementById("force-eject-confirm") ? 1 : 0;
        w.__nsForceEjectConfirmObserver?.disconnect();
        w.__nsForceEjectConfirmObserver = new MutationObserver((mutations) => {
          if (document.getElementById("force-eject-confirm")) {
            w.__nsForceEjectConfirmSeen = (w.__nsForceEjectConfirmSeen ?? 0) + 1;
            return;
          }
          for (const mutation of mutations) {
            for (const node of mutation.addedNodes) {
              if (node instanceof Element
                && (node.id === "force-eject-confirm" || node.querySelector("#force-eject-confirm"))) {
                w.__nsForceEjectConfirmSeen = (w.__nsForceEjectConfirmSeen ?? 0) + 1;
              }
            }
          }
        });
        w.__nsForceEjectConfirmObserver.observe(document.body, { childList: true, subtree: true });
      });
      await latchToasts();
      await freshClick('button[data-action="eject-runtime-optical"]');
      let stoppedEjectToastLines: string[] = [];
      await browser.waitUntil(async () => {
        stoppedEjectToastLines = await latchedToastLines();
        const profile = readManifest(library)[0];
        const labelText = await freshText(".configuration-content--optical .file-path").catch(() => "");
        const ejectDisabled = !(await freshEnabled('button[data-action="eject-runtime-optical"]').catch(() => true));
        return stoppedEjectToastLines.includes("Disc ejected")
          && profile.runtime_optical_media == null
          && labelText.includes("No disc inserted")
          && ejectDisabled;
      }, {
        timeout: 15_000,
        interval: 100,
        timeoutMsg: "Stopped Mac Settings Eject Disc did not clear media, UI label, and toast without dialog",
      });
      const stoppedForceEjectModalSeen = await browser.execute(() => {
        const w = window as typeof window & {
          __nsForceEjectConfirmSeen?: number;
          __nsForceEjectConfirmObserver?: MutationObserver;
        };
        w.__nsForceEjectConfirmObserver?.disconnect();
        return w.__nsForceEjectConfirmSeen ?? -1;
      });
      expect(stoppedForceEjectModalSeen).toBe(0);
      expect(await $("#force-eject-confirm").isExisting()).toBe(false);
      expect(stoppedEjectToastLines).toContain("Disc ejected");
      expect(readManifest(library)[0].runtime_optical_media ?? null).toBeNull();
      expect(await freshText(".configuration-content--optical .file-path")).toContain("No disc inserted");

      await freshClick('[data-action="back-to-library"]', { what: "Done with stopped-Mac optical settings" });
      await browser.waitUntil(async () => (await browser.getWindowHandles()).length === 1, {
        timeout: 10_000,
        timeoutMsg: "Closing Mac Settings did not return to a single Library window",
      });
      await browser.tauri.switchWindow("main");

      mergeConsoleOpticalEvidence(artifacts, {
        guestBlocksRead,
        authenticPowerDown: true,
        shutdownDumpComplete: shutdownExit.dumpDone,
        shutdownExit,
        finalProductState: "Stopped",
        stoppedMacInsertEnabledEject: true,
        stoppedMacEjectSkippedConfirmDialog: stoppedForceEjectModalSeen === 0,
        stoppedMacConfirmObserverMatches: stoppedForceEjectModalSeen,
        stoppedMacEjectClearedProfile: true,
        stoppedMacEjectUiCleared: true,
        stoppedMacEjectToastShown: true,
        stoppedMacEjectToastText: "Disc ejected",
      });
    }
    if (phase === "console-exchange") {
      // AtaFormatStats reports the populated slave independently from the
      // master/system disk. Require that exact formatter segment so unrelated
      // system traffic cannot satisfy the visible Exchange pulse.
      const slaveStats = [...shutdownText.matchAll(
        /slave_cmd=(\d+) identify=(\d+) init_params=(\d+) read=(\d+) write=(\d+) sec_rd=(\d+) sec_wr=(\d+)/g,
      )];
      const finalSlave = slaveStats.at(-1);
      if (!finalSlave) throw new Error("Console Exchange journey produced no populated-slave ATA telemetry");
      const [guestSlaveCommands, guestSlaveIdentifyCommands, guestSlaveInitParamsCommands,
        guestSlaveReadCommands, guestSlaveWriteCommands, guestSlaveSectorsRead,
        guestSlaveSectorsWritten] = finalSlave.slice(1).map(Number);
      if (guestSlaveCommands <= 0 || guestSlaveSectorsRead + guestSlaveSectorsWritten <= 0) {
        throw new Error("Console Exchange journey produced no successful guest slave-sector transfers");
      }
      const evidencePath = path.join(artifacts, "console-exchange-activity.json");
      const evidence = JSON.parse(fs.readFileSync(evidencePath, "utf8"));
      fs.writeFileSync(evidencePath, `${JSON.stringify({
        ...evidence,
        guestSlaveCommands,
        guestSlaveIdentifyCommands,
        guestSlaveInitParamsCommands,
        guestSlaveReadCommands,
        guestSlaveWriteCommands,
        guestSlaveSectorsRead,
        guestSlaveSectorsWritten,
        authenticPowerDown: true,
        shutdownDumpComplete: shutdownExit.dumpDone,
        shutdownExit,
        finalProductState: "Stopped",
      }, null, 2)}\n`);
    }
    if (phase === "console-lifecycle") {
      const evidencePath = path.join(artifacts, "console-lifecycle.json");
      const evidence = JSON.parse(fs.readFileSync(evidencePath, "utf8"));
      fs.writeFileSync(evidencePath, `${JSON.stringify({
        ...evidence,
        shutdownConsumer: shutdownMarker,
        authenticPowerDown: true,
        shutdownDumpComplete: shutdownExit.dumpDone,
        shutdownExit,
        finalProductState: "Stopped",
      }, null, 2)}\n`);
    }
  });

  // The `console` phase lived here: it rendered a stopped Mac's Console from a ?console= URL and
  // checked the stopped notice, the device strip and the Start button. The surface tour now does
  // all three, plus the toolbar composition and the activity tray -- and does it without assets,
  // whereas this phase required the single-VM library `create` leaves behind.
  //
  // Retired rather than kept because it is a strictly smaller, more expensive copy of something in
  // the tier that runs before every commit. (#830) Nothing it asserted was dropped.

  /**
   * The standalone Mac Settings window against a RUNNING guest.
   *
   * The panel keeps every section reachable and displays the concrete lock notes when
   * running state is REAL rather than a boolean passed to a render function, while leaving
   * the guest Console usable beside it.
   */
  (phase === "console-settings" ? it : it.skip)("splits settings by state against a live guest", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vm = manifest[0] as { id: string; name: string };

    const sectionKeys = async (): Promise<string[]> => browser.execute(() =>
      Array.from(document.querySelectorAll(".console-settings__tab"))
        .map((tab) => (tab as HTMLElement).dataset.section || ""));

    // ---- stopped: the panel is whole ------------------------------------
    await browser.tauri.switchWindow("main");
    await freshClick(`.vm-row[data-id="${vm.id}"]`);
    await freshClick(`.detail-header button[data-action="settings"][data-id="${vm.id}"]`);
    await browser.waitUntil(async () => (await browser.getWindowHandles()).length >= 2, {
      timeout: 30_000, timeoutMsg: "Mac Settings did not open this Mac's window",
    });
    await focusMacSettings(vm.id);
    await waitForFreshDisplayed(".console-settings__shell", { timeout: 30_000 });
    const stoppedSections = await sectionKeys();
    for (const key of ["input", "sound", "network", "advanced"]) {
      expect(stoppedSections).toContain(key);
    }

    await freshClick('.console-settings__tab[data-section="network"]');
    expect(await freshValue("#setting-ethernet-adapter")).toBe("gmac");
    const connection = await freshValue("#setting-ether");
    for (const adapter of ["host-call", "gmac", "host-call"]) {
      await waitForFreshDisplayed("#setting-ethernet-adapter");
      await browser.execute((value) => {
        const select = document.querySelector<HTMLSelectElement>("#setting-ethernet-adapter")!;
        select.value = value;
        select.dispatchEvent(new Event("change", { bubbles: true }));
      }, adapter);
      await browser.waitUntil(() => fs.readFileSync(path.join(library, vm.id, "prefs"), "utf8")
        .split("\n").includes(`ethernet_adapter ${adapter}`), {
        timeoutMsg: `Mac Settings did not save Ethernet adapter ${adapter}`,
      });
      expect(await freshValue("#setting-ether")).toBe(connection);
    }

    // Park on a stopped-only section so runtime locking can be observed on the live transition.
    await freshClick('.console-settings__tab[data-section="input"]');
    await browser.waitUntil(async () =>
      (await $(".console-settings__body").getHTML()).includes("setting-hotkey"), {
      timeout: 15_000, timeoutMsg: "Input never rendered before starting the Mac",
    });

    // ---- start it -------------------------------------------------------
    // The fixture is qualified by a REAL boot before this phase runs, so `last_run.log`
    // already contains a settled-Finder marker from that boot. Waiting on the marker alone
    // therefore passes instantly and asserts nothing -- measured: the first version of this
    // phase "reached READY" in 385ms without booting anything. Anchor to a log that is both
    // NEW and newer than this launch, the same way the host-3D phase above does.
    const activeLogLink = path.join(library, vm.id, "last_run.log");
    const previousLog = (() => {
      try { return fs.realpathSync(activeLogLink); } catch { return ""; }
    })();
    const launchedAt = Date.now();
    await focusMacList();
    await freshClick(`.detail-header [data-action="launch"][data-id="${vm.id}"]`);
    await acceptStartupGraphics();
    await browser.waitUntil(async () => {
      try {
        const candidate = fs.realpathSync(activeLogLink);
        if (candidate === previousLog) return false;
        if (fs.statSync(candidate).mtimeMs < launchedAt - 1_000) return false;
        return fs.readFileSync(candidate, "utf8").includes("[READY] desktop settled");
      } catch { return false; }
    }, { timeout: 420_000, interval: 500, timeoutMsg: "Guest did not reach the settled Finder boundary" });

    // The packaged fixture uses NAT. Observe the selected driver servicing a
    // real receive interrupt while the Mac is still running in Settings.
    await browser.waitUntil(() => {
      const guestLog = fs.readFileSync(activeLogLink, "utf8");
      return guestLog.includes("[ETHER-NDRV] guest-init-return=1")
        && guestLog.includes("[ETHER-PCI] guest dispatch and OT bracket returned");
    }, { timeout: 30_000, timeoutMsg: "Guest did not receive through the selected Ethernet driver" });

    // ---- running: stable item/value list, correctly locked editors --------
    await focusMacSettings(vm.id);
    // #3685: the product locks the Input section with an ancestor `<fieldset disabled>`
    // (settings/sections.ts), not a `disabled` attribute on each control. The embedded driver's
    // isEnabled() returns `!el.disabled`, which ignores the fieldset, so ask the page whether the
    // control matches `:disabled` and whether the lock group and its note are what disabled it.
    await browser.waitUntil(async () => browser.execute(() => {
      const hotkey = document.querySelector("#setting-hotkey");
      const group = hotkey?.closest("fieldset.configuration-lock-group");
      return Boolean(hotkey?.matches(":disabled") && group?.hasAttribute("disabled")
        && document.querySelector("#input-lock-note")?.textContent?.includes("Shut down"));
    }), {
      timeout: 30_000, interval: 250, timeoutMsg: "Input settings did not lock while the Mac runs",
    });
    const runningSections = await sectionKeys();
    expect(runningSections).toEqual(stoppedSections);
    const body = await $(".console-settings__body").getHTML();
    expect(body).toContain("setting-hotkey");
    const blockedText = await freshText(".console-settings__body");
    expect(blockedText).toContain("Shut down");
    await focusMacList();
    await freshClick(`.detail-header [data-action="show-vm"][data-id="${vm.id}"]`);
    await waitForSdl3RunningPanel(vm.id);
    const guestWidth = (await captureSdl3FramePixels(vm.id)).width;
    expect(guestWidth).toBeGreaterThan(320);
    await focusMacSettings(vm.id);

    // Structured evidence, like every other owned phase: the runner refuses a phase that
    // publishes nothing, so a selector drift cannot pass as a silent skip.
    fs.writeFileSync(path.join(artifacts, "console-settings.json"), JSON.stringify({
      sectionsWhileStopped: stoppedSections,
      sectionsWhileRunning: runningSections,
      blockedGroupText: blockedText.replace(/\s+/g, " ").trim(),
      guestWidthInIndependentWindow: guestWidth,
      parkedSectionBeforeStart: "input",
      parkedSectionRetainedWithLockedControls: body.includes("setting-hotkey"),
      // Recorded so a future reader can tell a real boot from a stale-log pass at a glance.
      guestReachedSettledFinder: true,
      secondsFromLaunchToSettledFinder: Math.round((Date.now() - launchedAt) / 1000),
    }, null, 2));
    await browser.saveScreenshot(path.join(artifacts, "console-settings-running.png"));
  });

  (phase === "console-routing" ? it : it.skip)("keeps two live VM consoles and their input routes independent", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    let manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const original = manifest[0] as { id: string; name: string };

    await browser.tauri.switchWindow("main");
    await freshClick(`.vm-row[data-id="${original.id}"]`);
    await freshClick(`button[data-action="vm-actions"][data-id="${original.id}"]`);
    await freshClick(`#context-menu button[data-action="duplicate"][data-id="${original.id}"]`);
    await browser.waitUntil(async () => {
      try {
        manifest = readManifest(library);
        return manifest.length === 2 && (await $$(".vm-row")).length === 2;
      } catch {
        return false;
      }
    }, { timeout: 60_000, interval: 250, timeoutMsg: "Production Duplicate did not create the second isolated VM" });
    const duplicate = manifest.find((vm: { id: string }) => vm.id !== original.id) as { id: string; name: string };
    expect(duplicate.name).toBe(`${original.name} (Copy)`);
    await configureVmInputTrace([original.id, duplicate.id]);

    const signatures = new Map<string, { width: number; height: number; hash: string }>();
    for (const vm of [original, duplicate]) {
      await focusMacList();
      await freshClick(`.vm-row[data-id="${vm.id}"]`);
      await freshClick(`.detail-header button[data-action="launch"][data-id="${vm.id}"]`);
      await acceptStartupGraphics();
      await waitForSdl3RunningPanel(vm.id);
      await waitForGuestPixels(vm.id, 180_000);
      const signature = await guestCanvasSignature(vm.id);
      expect(signature.width).toBe(640);
      expect(signature.height).toBe(480);
      expect(signature.hash).not.toBe("");
      signatures.set(vm.id, signature);
      await browser.saveScreenshot(path.join(artifacts, `webview-console-routing-${vm.id}.png`));
    }
    // WHY qualify boots sequentially: the NewWorld harness has a separately
    // tracked nondeterministic pre-Finder Program-vector wall under concurrent
    // cold-start load. Routing acceptance begins once both independently
    // qualified guests are simultaneously alive; simultaneous cold boot is
    // not part of this Console ownership claim.
    expect(await browser.getWindowHandles()).toHaveLength(1);

    const newestLog = (vmId: string): string => {
      const logsDir = path.join(library, vmId, "logs");
      const newest = fs.readdirSync(logsDir)
        .filter((name) => name.endsWith(".log"))
        .map((name) => ({ name, modified: fs.statSync(path.join(logsDir, name)).mtimeMs }))
        .sort((left, right) => right.modified - left.modified)[0];
      return newest ? fs.readFileSync(path.join(logsDir, newest.name), "utf8") : "";
    };
    const traceStarts = new Map([
      [original.id, newestLog(original.id).length],
      [duplicate.id, newestLog(duplicate.id).length],
    ]);
    const newTrace = (vmId: string) => newestLog(vmId).slice(traceStarts.get(vmId) ?? 0);

    await sendSdl3KeyChord(original.id, [0x00]); // ADB 0x00 into original VM via RPC.
    await browser.waitUntil(async () => translatedKeyWasPaired(newTrace(original.id), "00"), {
      timeout: 10_000,
      timeoutMsg: `${original.name} input did not reach its own emulator`,
    });

    await sendSdl3KeyChord(duplicate.id, [0x0b]); // ADB 0x0b into duplicate VM via RPC.
    await browser.waitUntil(async () => translatedKeyWasPaired(newTrace(duplicate.id), "0b"), {
      timeout: 10_000,
      timeoutMsg: `${duplicate.name} input did not reach its own emulator`,
    });
    // Give both stderr-reader threads a bounded flush interval before proving
    // absence. Own-route presence is necessary, but a mirrored event must not
    // escape merely because the non-owning log was sampled first.
    await browser.pause(500);
    if (/(?:SDL|ADB|RPC|VNC) key (?:down|up) .*mac=0x00/.test(newTrace(duplicate.id))) {
      throw new Error(`${original.name} input was cross-routed into ${duplicate.name}`);
    }
    if (/(?:SDL|ADB|RPC|VNC) key (?:down|up) .*mac=0x0b/.test(newTrace(original.id))) {
      throw new Error(`${duplicate.name} input was cross-routed into ${original.name}`);
    }

    fs.writeFileSync(path.join(artifacts, "console-routing.json"), `${JSON.stringify({
      windows: [
        { id: original.id, name: original.name, frame: signatures.get(original.id) },
        { id: duplicate.id, name: duplicate.name, frame: signatures.get(duplicate.id) },
      ],
      inputRoutes: [
        { console: original.id, macKeycode: "0x00", ownPair: true, absentFrom: duplicate.id },
        { console: duplicate.id, macKeycode: "0x0b", ownPair: true, absentFrom: original.id },
      ],
      transportBoundary: "Each native SDL3 Console and its input share one Mac-scoped authenticated RPC + SHM channel",
    }, null, 2)}\n`);

    // Window state is keyed by VM identity, so two live Consoles must not share
    // a frame or mislabel each other's controls. Input routing above proved transport ownership; this proves
    // window ownership on the same already-booted pair, which is why it extends
    // this phase rather than paying for two more cold starts.
    interface PersistedConsoleFrame {
      version: number; x: number; y: number; width: number; height: number; fullscreen: boolean;
    }
    const readConsoleWindowState = (vmId: string) => browser.execute((id) => JSON.parse(
      localStorage.getItem(`siliconsheep.console-window.${id}`) || "null"
    ), vmId) as Promise<PersistedConsoleFrame | null>;
    const settledConsoleWindowState = async (vmId: string, name: string) => {
      let previous: string | null = null;
      let settled: string | null = null;
      await browser.waitUntil(async () => {
        const current = JSON.stringify(await readConsoleWindowState(vmId));
        const stable = current !== "null" && current === previous;
        previous = current;
        if (stable) settled = current;
        return stable;
      }, {
        timeout: 15_000,
        interval: 300,
        timeoutMsg: `${name} Console did not settle its own persisted window geometry ` +
          "— a second Console writing the same state key looks exactly like this",
      });
      return JSON.parse(settled!) as PersistedConsoleFrame;
    };
    const baseRect = await sdl3WindowFrame(original.id);
    const ORIGIN_OFFSET = { x: 140, y: 100 };
    const requestedOrigins = new Map<string, { x: number; y: number }>([
      [original.id, { x: baseRect.x, y: baseRect.y }],
      [duplicate.id, { x: baseRect.x + ORIGIN_OFFSET.x, y: baseRect.y + ORIGIN_OFFSET.y }],
    ]);
    const observedFrames = new Map<string, { x: number; y: number; width: number; height: number }>();
    const persistedFrames = new Map<string, PersistedConsoleFrame>();

    for (const vm of [original, duplicate]) {
      const requested = requestedOrigins.get(vm.id)!;
      const current = await sdl3WindowFrame(vm.id);
      await setSdl3WindowFrame(vm.id, {
        x: requested.x,
        y: requested.y,
        width: current.width,
        height: current.height,
        setPos: true,
      });
      const persisted = await settledConsoleWindowState(vm.id, vm.name);
      expect(persisted.fullscreen).toBe(false);
      expect([persisted.x, persisted.y, persisted.width, persisted.height]
        .every((value) => Number.isFinite(value))).toBe(true);
      observedFrames.set(vm.id, await sdl3WindowFrame(vm.id));
      persistedFrames.set(vm.id, persisted);
    }

    const originalObserved = observedFrames.get(original.id)!;
    const duplicateObserved = observedFrames.get(duplicate.id)!;
    const ORIGIN_TOLERANCE = 16;
    expect(Math.abs(originalObserved.x - duplicateObserved.x)).toBeGreaterThan(ORIGIN_TOLERANCE);
    expect(Math.abs(originalObserved.y - duplicateObserved.y)).toBeGreaterThan(ORIGIN_TOLERANCE);
    expect(persistedFrames.get(original.id)!.x).not.toBe(persistedFrames.get(duplicate.id)!.x);
    expect(persistedFrames.get(original.id)!.y).not.toBe(persistedFrames.get(duplicate.id)!.y);

    // Every control in Library's running Mac panel must address the selected Mac.
    const toolbarOwnership = () => browser.execute(() => {
      const panel = document.querySelector(".sdl3-running-panel");
      return {
        ids: Array.from(panel?.querySelectorAll<HTMLElement>("[data-id]") ?? [])
          .map((node) => node.dataset.id || ""),
        detailTitle: document.querySelector<HTMLElement>(".detail-header__title")?.textContent?.trim() || "",
        devices: Array.from(document.querySelectorAll<HTMLElement>(".console-device-status"))
          .map((node) => node.innerText).join(" | "),
      };
    });
    const toolbars = new Map<string, Awaited<ReturnType<typeof toolbarOwnership>>>();
    for (const vm of [original, duplicate]) {
      await focusMacList();
      await freshClick(`.vm-row[data-id="${vm.id}"]`);
      await waitForSdl3RunningPanel(vm.id);
      const toolbar = await toolbarOwnership();
      expect(toolbar.ids.length).toBeGreaterThan(0);
      expect(toolbar.ids.every((id) => id === vm.id)).toBe(true);
      expect(toolbar.detailTitle).toContain(vm.name);
      expect(toolbar.devices).not.toBe("");
      toolbars.set(vm.id, toolbar);
    }

    // Close both native SDL3 displays (Keep Running) and reopen them via Bring Display to Front.
    for (const vm of [original, duplicate]) {
      await focusMacList();
      await freshClick(`.vm-row[data-id="${vm.id}"]`);
      await waitForSdl3RunningPanel(vm.id);
      await requestSdl3CloseModal(vm.id);
      await waitForFreshDisplayed("#console-close-modal");
      await freshClick('button[data-close-decision="keep-running"]');
      await browser.waitUntil(async () => !(await $("#console-close-modal").isExisting()), {
        timeout: 15_000,
        timeoutMsg: `Keep Running did not dismiss close modal for ${vm.name}`,
      });
    }
    expect(await browser.getWindowHandles()).toHaveLength(1);
    for (const vm of [original, duplicate]) {
      await expect($(`.vm-row[data-id="${vm.id}"] .vm-row__state`))
        .toHaveText(expect.stringMatching(RUNNING_VM_STATE));
    }

    const restoredFrames = new Map<string, { x: number; y: number; width: number; height: number }>();
    for (const vm of [original, duplicate]) {
      await focusMacList();
      await freshClick(`.vm-row[data-id="${vm.id}"]`);
      await freshClick(`.detail-header button[data-action="show-vm"][data-id="${vm.id}"]`);
      await waitForSdl3RunningPanel(vm.id);
      const remembered = observedFrames.get(vm.id)!;
      await browser.waitUntil(async () => {
        const rect = await sdl3WindowFrame(vm.id);
        return Math.abs(rect.x - remembered.x) <= ORIGIN_TOLERANCE &&
          Math.abs(rect.y - remembered.y) <= ORIGIN_TOLERANCE;
      }, {
        timeout: 15_000,
        interval: 100,
        timeoutMsg: `Reopened ${vm.name} SDL3 Console did not restore its own remembered origin`,
      });
      expect(await $('.sdl3-running-panel button[data-action="toggle-sdl3-fullscreen"]').getText()).toBe("Full Screen");
      restoredFrames.set(vm.id, await sdl3WindowFrame(vm.id));
    }
    expect(Math.abs(restoredFrames.get(original.id)!.x - restoredFrames.get(duplicate.id)!.x))
      .toBeGreaterThan(ORIGIN_TOLERANCE);
    expect(Math.abs(restoredFrames.get(original.id)!.y - restoredFrames.get(duplicate.id)!.y))
      .toBeGreaterThan(ORIGIN_TOLERANCE);

    fs.writeFileSync(path.join(artifacts, "console-routing-window-scoping.json"), `${JSON.stringify({
      windows: [original, duplicate].map((vm) => ({
        id: vm.id,
        name: vm.name,
        requestedOrigin: requestedOrigins.get(vm.id),
        observedFrame: observedFrames.get(vm.id),
        persistedFrame: persistedFrames.get(vm.id),
        restoredFrame: restoredFrames.get(vm.id),
        toolbar: toolbars.get(vm.id),
      })),
      stateKey: "siliconsheep.console-window.<vmId>",
      discriminator: "window origin — dynamic_resize lets both Consoles refit their size to the same 640x480 guest",
    }, null, 2)}\n`);

    // Stop both through Library's per-Mac power control. The running Mac must
    // keep its running controls when the sibling is force-stopped.
    const forceStopFromLibrary = async (vm: { id: string; name: string }) => {
      await focusMacList();
      await freshClick(`.vm-row[data-id="${vm.id}"]`);
      await waitForSdl3RunningPanel(vm.id);
      await freshClick(`.detail-header button[data-action="console-power"][data-id="${vm.id}"]`);
      await waitForFreshDisplayed("#console-power-modal");
      await freshClick('button[data-power-decision="force-stop"]');
      await waitForFreshDisplayed("#force-stop-confirm", {
        timeout: 10_000,
        timeoutMsg: `${vm.name} did not raise its own Force Stop confirmation`,
      });
      expect(await freshText("#force-stop-confirm")).toContain(vm.name);
      await freshClick('#force-stop-confirm [data-modal="confirm"]');
      await browser.waitUntil(async () => $(`button[data-action="launch"][data-id="${vm.id}"]`).isDisplayed(), {
        timeout: 45_000,
        interval: 250,
        timeoutMsg: `${vm.name} did not return to its stopped controls`,
      });
    };

    await forceStopFromLibrary(duplicate);
    await freshClick(`.vm-row[data-id="${original.id}"]`);
    await waitForSdl3RunningPanel(original.id);
    await expect($(`.detail-header button[data-action="console-power"][data-id="${original.id}"]`)).toBeDisplayed();
    expect(await $(`button[data-action="launch"][data-id="${original.id}"]`).isExisting()).toBe(false);

    await forceStopFromLibrary(original);
    await focusMacList();
    await browser.waitUntil(async () => browser.execute(() => (
      Array.from(document.querySelectorAll<HTMLElement>(".vm-row"))
        .every((row) => !row.innerText.includes("Running"))
    )), { timeout: 30_000, timeoutMsg: "Both routed VMs did not return to stopped state" });

    // Deleting one VM must take only that VM's window state with it. Delete asks
    // through the in-app #delete-mac-confirm dialog since #1029, not window.confirm.
    await freshClick(`.vm-row[data-id="${duplicate.id}"]`);
    await freshClick(`button[data-action="vm-actions"][data-id="${duplicate.id}"]`);
    await freshClick(`#context-menu button[data-action="delete"][data-id="${duplicate.id}"]`);
    await waitForFreshDisplayed("#delete-mac-confirm");
    await freshClick('#delete-mac-confirm [data-modal="confirm"]');
    await browser.waitUntil(async () => {
      const remaining = readManifest(library);
      return remaining.length === 1 && remaining[0].id === original.id;
    }, { timeout: 60_000, interval: 250, timeoutMsg: "Delete did not remove only the duplicated VM" });
    const windowStateAfterDelete = await browser.execute((deletedId, keptId) => ({
      deleted: localStorage.getItem(`siliconsheep.console-window.${deletedId}`),
      kept: localStorage.getItem(`siliconsheep.console-window.${keptId}`),
    }), duplicate.id, original.id);
    expect(windowStateAfterDelete.deleted).toBe(null);
    expect(windowStateAfterDelete.kept).not.toBe(null);
  });

  (["console-live", "console-interaction", "ati-resize", "standard-resize"].includes(phase) ? it : it.skip)("opens the real interactive guest display in its VM console", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = phaseArtifactRoot(library);
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const interactionUiDump = ["console-interaction", "ati-resize", "standard-resize"].includes(phase)
      ? path.join(artifacts, "console-interaction-ui")
      : undefined;

    await browser.tauri.switchWindow("main");
    if (["ati-resize", "standard-resize"].includes(phase)) {
      // Imported profiles retain their resize choice. Exercise the persisted product controls.
      await freshClick(`.vm-row[data-id="${vmId}"]`);
      await freshClick(`.detail-header button[data-action="settings"][data-id="${vmId}"]`);
      const label = `configuration-${vmId.replace(/[^a-zA-Z0-9_-]/g, "-")}`;
      try {
        await focusMacSettings(vmId);
      } catch (error) {
        await browser.switchToWindow("main");
        await browser.saveScreenshot(path.join(artifacts, "resize-settings-failure.png"));
        fs.writeFileSync(path.join(artifacts, "resize-settings-failure.json"), JSON.stringify(await browser.execute(async () => {
          const t=window as unknown as {__TAURI_INTERNALS__:{invoke:(command:string)=>Promise<unknown>}};
          return {text:document.body.innerText, windows:await t.__TAURI_INTERNALS__.invoke("plugin:window|get_all_windows")};
        }),null,2));
        throw error;
      }
      await freshClick('button[data-action="switch-section"][data-section="display"]');
      for (const [selector, value] of [["#setting-graphics-adapter", phase === "standard-resize" ? "default" : "rage128"],
        ["#setting-dynamic_resize", "true"],
        ...(phase === "standard-resize" && process.env.NS_TEST_RESIZE_SKIP_MANUAL_ALTERNATIVE !== "1"
          ? [["#setting-video_mode_list", "full"]] : [])]) {
        await waitForFreshDisplayed(selector);
        await browser.execute((selector, value) => {
          const select = document.querySelector<HTMLSelectElement>(selector);
          if (!select || select.disabled) throw new Error(`Unavailable display control: ${selector}`);
          select.value = value;
          select.dispatchEvent(new Event("change", { bubbles: true }));
        }, selector, value);
        await browser.waitUntil(() => selector.includes("graphics")
          ? readManifest(library)[0]?.ati_graphics === (phase !== "standard-resize")
            && readManifest(library)[0]?.r100_graphics !== true
          : selector === "#setting-video_mode_list"
            ? /^video_mode_list full$/m.test(fs.readFileSync(path.join(library, vmId, "prefs"), "utf8"))
            : /^dynamic_resize true$/m.test(fs.readFileSync(path.join(library, vmId, "prefs"), "utf8")),
        { timeoutMsg: `ATI resize setting did not persist: ${selector}` });
      }
      // Keep the driver's evaluation channel alive while closing the other WebView.
      await browser.tauri.switchWindow("main");
      await browser.execute(async (label) => {
        const tauri = window as unknown as { __TAURI_INTERNALS__: {
          invoke: (command: string, args: object) => Promise<unknown>;
        }};
        await tauri.__TAURI_INTERNALS__.invoke("plugin:window|close", { label });
      }, label);
    }
    await configureVmInputTrace([vmId], interactionUiDump);
    await freshClick(`button[data-action="launch"][data-id="${vmId}"]`);
    await acceptStartupGraphics();
    await waitForSdl3RunningPanel(vmId);
    expect(await browser.getWindowHandles()).toHaveLength(1);
    await waitForGuestPixels(vmId, 60_000);
    const startupColorDominance = await guestColorDominance(vmId);
    if (startupColorDominance.blue <= startupColorDominance.red) {
      throw new Error(`Guest startup blue/red channel regression: ${JSON.stringify(startupColorDominance)}`);
    }

    let pinnedRun: string | null = null;
    const exactLogText = () => {
      const result = readExactManagedLog(path.join(library, vmId), process.env.NS_SLOT_BINARY);
      const token = JSON.stringify(result.identity);
      if (pinnedRun && pinnedRun !== token) throw new Error("FATAL-HARNESS: Console run identity changed");
      if (!pinnedRun) {
        if (!managedEmulatorProcesses(path.join(library, vmId)).includes(result.identity.emulatorPid)) {
          throw new Error("FATAL-HARNESS: SDL3 Console process is not the exact leased emulator");
        }
        pinnedRun = token;
        fs.writeFileSync(path.join(artifacts, "console-exact-run-identity.json"), JSON.stringify(result.identity, null, 2));
      }
      return result.text;
    };
    const consoleLogText = exactLogText;
    await browser.waitUntil(async () => {
      const log = consoleLogText();
      return log.includes("[WINDOW] created #1") && log.includes("requested_visible=1");
    }, {
      timeout: 15_000,
      interval: 100,
      timeoutMsg: "SheepStation-supervised emulator did not create the visible native SDL3 console window",
    });
    await browser.waitUntil(async () => {
      const indicator = $('[data-device-activity="system"]');
      const events = Number(await indicator.getAttribute("data-activity-events"));
      return events > 0 && (await indicator.getAttribute("class")).includes("console-device-status--active");
    }, {
      timeout: 15_000,
      interval: 100,
      timeoutMsg: "Real ATA transfers did not reach the Console system-disk activity indicator",
    });
    const activeActivityStyle = await browser.execute(() => {
      const icon = document.querySelector<HTMLElement>('[data-device-activity="system"] .console-device-status__icon');
      const probe = document.createElement("span");
      probe.style.color = "var(--ss-accent)";
      document.body.appendChild(probe);
      const dimProbe = document.createElement("span");
      dimProbe.style.color = "var(--ss-text-dim)";
      document.body.appendChild(dimProbe);
      const theme = getComputedStyle(document.documentElement);
      const themeKey = JSON.stringify([matchMedia("(prefers-color-scheme: light)").matches,
        theme.getPropertyValue("--ss-text-dim"), theme.getPropertyValue("--ss-accent")]);
      const dimColor = getComputedStyle(dimProbe).color;
      dimProbe.remove();
      const svg = icon?.querySelector("svg");
      const result = { dimColor, themeKey, activeColor: icon ? getComputedStyle(icon).color : "", accentColor: getComputedStyle(probe).color,
        svgColor: svg ? getComputedStyle(svg).color : "" };
      probe.remove();
      return result;
    });
    expect(activeActivityStyle.activeColor).toBe(activeActivityStyle.accentColor);
    expect(activeActivityStyle.svgColor).toBe(activeActivityStyle.accentColor);
    type SystemIdleSample = ReturnType<typeof collectSystemIdleSample>;
    let systemIdleEvidence: SystemIdleSample = { label: "", active: true, events: -1, color: "", svgColor: "",
      themeKey: "", wall: 0, nodeIdentity: 0 };
    let activityThemeConfound = false;
    const systemIdleHistory: SystemIdleSample[] = [];
    const systemIdleSummary = { first: null as SystemIdleSample | null, counterChanges: 0, nodeChanges: 0,
      minimumEvents: Infinity, maximumEvents: -Infinity };
    let systemIdleSamples = 0;
    let systemIdleBestStreak = 0;
    let systemIdleEvents = -1;
    let systemIdleSampleCount = 0;
    await browser.waitUntil(async () => {
      systemIdleEvidence = await browser.execute(collectSystemIdleSample);
      if (systemIdleEvidence.themeKey !== activeActivityStyle.themeKey) {
        activityThemeConfound = true;
        return true;
      }
      const prior = systemIdleHistory[systemIdleHistory.length - 1];
      systemIdleSummary.first ??= systemIdleEvidence;
      if (prior && prior.events !== systemIdleEvidence.events) systemIdleSummary.counterChanges++;
      if (prior && prior.nodeIdentity !== systemIdleEvidence.nodeIdentity) systemIdleSummary.nodeChanges++;
      systemIdleSummary.minimumEvents = Math.min(systemIdleSummary.minimumEvents, systemIdleEvidence.events);
      systemIdleSummary.maximumEvents = Math.max(systemIdleSummary.maximumEvents, systemIdleEvidence.events);
      systemIdleHistory.push(systemIdleEvidence);
      if (systemIdleHistory.length > 120) systemIdleHistory.shift();
      systemIdleSampleCount += 1;
      const idle = systemIdleEvidence.label === "Idle" && !systemIdleEvidence.active &&
        systemIdleEvidence.color === activeActivityStyle.dimColor
        && systemIdleEvidence.svgColor === activeActivityStyle.dimColor && systemIdleEvidence.color !== ""
        && systemIdleEvidence.color !== activeActivityStyle.activeColor;
      systemIdleSamples = idle && systemIdleEvidence.events === systemIdleEvents
        ? systemIdleSamples + 1
        : idle ? 1 : 0;
      systemIdleBestStreak = Math.max(systemIdleBestStreak, systemIdleSamples);
      systemIdleEvents = systemIdleEvidence.events;
      return systemIdleSamples >= 10;
    }, {
      timeout: 90_000,
      interval: 100,
      timeoutMsg: "System-disk activity indicator did not return to idle after the observed transfer",
    }).then(() => {
      if (activityThemeConfound) throw new Error("FATAL-HARNESS: Console activity theme changed during observation");
    }).catch(async (cause) => {
      const failure = await browser.execute(() => {
        const nodes = Array.from(document.querySelectorAll<HTMLElement>('[data-device-activity="system"]'));
        const describe = (node: Element) => {
          const style = getComputedStyle(node);
          const rect = node.getBoundingClientRect();
          const matchingRules: string[] = [];
          const visit = (rules: CSSRuleList) => {
            for (const rule of Array.from(rules)) {
              if (rule instanceof CSSMediaRule && !matchMedia(rule.conditionText).matches) continue;
              if (rule instanceof CSSStyleRule) {
                try { if (node.matches(rule.selectorText)) matchingRules.push(rule.cssText); } catch { /* unsupported selector */ }
              } else if ("cssRules" in rule) visit((rule as CSSGroupingRule).cssRules);
            }
          };
          const unreadableStylesheets: string[] = [];
          for (const sheet of Array.from(document.styleSheets)) {
            try { visit(sheet.cssRules); } catch { unreadableStylesheets.push(sheet.href || "inline"); }
          }
          return { tag: node.tagName, classes: node.getAttribute("class"),
            matchingRules: matchingRules.slice(-96), unreadableStylesheets,
            connected: node.isConnected, color: style.color, display: style.display,
            visibility: style.visibility, opacity: style.opacity, filter: style.filter,
            transition: style.transition, rect: { x: rect.x, y: rect.y, width: rect.width, height: rect.height } };
        };
        return { wall: Date.now(), visibility: document.visibilityState, focused: document.hasFocus(),
          lightTheme: matchMedia("(prefers-color-scheme: light)").matches,
          reducedMotion: matchMedia("(prefers-reduced-motion: reduce)").matches,
          dimToken: getComputedStyle(document.documentElement).getPropertyValue("--ss-text-dim"),
          accentToken: getComputedStyle(document.documentElement).getPropertyValue("--ss-accent"),
          nodes: nodes.map((node) => ({ outerHTML: node.outerHTML, node: describe(node),
            descendants: Array.from(node.querySelectorAll(".console-device-status__icon, svg")).map(describe),
            ancestors: [node.parentElement, node.parentElement?.parentElement].filter((n): n is HTMLElement => Boolean(n)).map(describe) })) };
      }).catch((error) => ({ evidenceError: String(error) }));
      fs.writeFileSync(path.join(artifacts, "console-device-activity-failure.json"), JSON.stringify({
        cause: String(cause), totalSamples: systemIdleSampleCount, bestStreak: systemIdleBestStreak,
        activeActivityStyle, finalSample: systemIdleEvidence,
        summary: systemIdleSummary, lastSamples: systemIdleHistory, failure,
      }, null, 2));
      await browser.saveScreenshot(path.join(artifacts, "console-device-activity-failure.png")).catch(() => {});
      if (activityThemeConfound) {
        throw new Error(recordConsoleHarnessRefusal("console-activity-theme", JSON.stringify({ cause: String(cause),
          expectedTheme: activeActivityStyle.themeKey, observedTheme: systemIdleEvidence.themeKey }), artifacts));
      }
      const [load1, load5] = os.loadavg();
      throw new Error(
        `System-disk activity indicator did not return to idle after the observed transfer: ` +
        `label=${JSON.stringify(systemIdleEvidence.label)} active=${systemIdleEvidence.active} ` +
        `events=${systemIdleEvidence.events} color=${JSON.stringify(systemIdleEvidence.color)} ` +
        `activeColor=${JSON.stringify(activeActivityStyle.activeColor)} ` +
        `streak=${systemIdleSamples}/10 best=${systemIdleBestStreak} samples=${systemIdleSampleCount} ` +
        `load1=${load1.toFixed(2)} load5=${load5.toFixed(2)} (a still-climbing counter means real ` +
        `guest I/O, a static one with active=true means the indicator is stuck, active=false with ` +
        `color=activeColor means the idle style did not apply)`,
      );
    });
    const activityEvidence = {
      events: systemIdleEvidence.events,
      finalLabel: systemIdleEvidence.label,
      idleColor: systemIdleEvidence.color,
      idleSamples: systemIdleSamples,
    };
    expect(activityEvidence.idleColor).not.toBe(activeActivityStyle.activeColor);
    fs.writeFileSync(path.join(artifacts, "console-device-activity.json"), `${JSON.stringify({
      ...activityEvidence,
      summary: systemIdleSummary, lastSamples: systemIdleHistory,
      activeColor: activeActivityStyle.activeColor,
      accentColor: activeActivityStyle.accentColor,
      source: "successful native ATA sector counters exposed through supervised RPC",
    }, null, 2)}\n`);

    const activeLogText = exactLogText;
    const inputTrace = () => activeLogText();

    // Pointer motion via authenticated RPC 56 (before any click that could trigger ADB fallback).
    await sendSdl3Pointer(vmId, 8, 8);
    await sendSdl3Pointer(vmId, 480, 360);

    const traceStart = inputTrace().length;
    await sendSdl3KeyChord(vmId, [0x00]); // a
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.shift, 0x00]); // Shift-a
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.control, 0x00]); // Control-a
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.option, 0x00]); // Option-a
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x00]); // Command-a
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.left]);
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.right]);
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.down]);
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.up]);
    await browser.waitUntil(async () => {
      const trace = inputTrace().slice(traceStart);
      return ["00", "36", "38", "3a", "37", "3b", "3c", "3d", "3e"]
        .every((macKeycode) => translatedKeyWasPaired(trace, macKeycode));
    }, {
      timeout: 10_000,
      timeoutMsg: "Keyboard/modifier/navigation events did not reach the emulator's translated ADB delivery site",
    });

    const blurTraceStart = inputTrace().length;
    await sendSdl3Key(vmId, MAC_ADB_KEYCODES.shift, true);
    await sendSdl3Key(vmId, MAC_ADB_KEYCODES.shift, false);
    await browser.waitUntil(async () => {
      const trace = inputTrace().slice(blurTraceStart);
      return /(?:SDL|ADB|RPC|VNC) key down .*mac=0x38/.test(trace)
        && /(?:SDL|ADB|RPC|VNC) key up .*mac=0x38/.test(trace);
    }, {
      timeout: 10_000,
      timeoutMsg: "Shift press/release did not pair in SDL3 trace",
    });

    const emitSdl3MenuCommand = async (menuId: string) => {
      await browser.execute(async (targetId, idMenu) => {
        const tauri = window as unknown as {
          __TAURI_INTERNALS__: {
            invoke: (command: string, args: object) => Promise<unknown>;
          };
        };
        await tauri.__TAURI_INTERNALS__.invoke("plugin:event|emit_to", {
          target: { kind: "WebviewWindow", label: "main" },
          event: "sdl3-menu-command",
          payload: { id: targetId, menuId: idMenu },
        });
      }, vmId, menuId);
    };

    if (!["ati-resize", "standard-resize"].includes(phase)) {
      await emitSdl3MenuCommand("mac.pointer_grab");
      await browser.pause(200);
    }

    await latchToasts();
    await emitSdl3MenuCommand("devices.release");
    await browser.waitUntil(async () => (await latchedToasts()).includes("Guest input released"), {
      timeout: 10_000,
      interval: 200,
      timeoutMsg: "Release Input did not confirm a completed release through the supervisor",
    });

    // Bring Display to Front must reuse the existing supervised SDL3 window without
    // spawning duplicate WebViews.
    const handlesBeforeReopen = await browser.getWindowHandles();
    await focusMacList();
    await freshClick(`.vm-row[data-id="${vmId}"]`);
    await freshClick(`.detail-header button[data-action="show-vm"][data-id="${vmId}"]`);
    for (let attempt = 0; attempt < 8; attempt += 1) {
      await browser.pause(250);
      const handles = await browser.getWindowHandles();
      if (handles.length !== handlesBeforeReopen.length) {
        throw new Error("Bring Display to Front on an already-running Mac created a second window " +
          `(${handlesBeforeReopen.length} -> ${handles.length})`);
      }
    }
    await waitForSdl3RunningPanel(vmId);
    const liveFrameAfterFocus = await captureSdl3FramePixels(vmId);
    expect(liveFrameAfterFocus.width).toBeGreaterThan(0);

    if (["console-interaction", "ati-resize", "standard-resize"].includes(phase)) {
      await browser.waitUntil(async () => {
        const trace = activeLogText();
        if (/HOT-68K r24 page 50004d00 sampled/.test(trace)) {
          throw new Error(
            "Guest entered the documented 0x50004dxx SysError park before READY " +
            "(inspect the Console for the guest error dialog)",
          );
        }
        return trace.includes("[READY] desktop settled");
      }, {
        timeout: 180_000,
        interval: 500,
        timeoutMsg: "Installed guest did not reach the authentic settled Finder boundary",
      });
      if (!interactionUiDump) throw new Error("Console interaction UI observer was not configured");
      const setupAssistantEvidence = await settleFirstBootSetupAssistant(vmId, interactionUiDump);
      let previousSample = await sampleGuestCanvas(vmId);
      let stableSamples = 0;
      await browser.waitUntil(async () => {
        const currentSample = await sampleGuestCanvas(vmId);
        if (guestSampleDifference(previousSample, currentSample) < 0.0005) stableSamples += 1;
        else stableSamples = 0;
        previousSample = currentSample;
        return stableSamples >= 3;
      }, {
        timeout: 60_000,
        interval: 500,
        timeoutMsg: "Finder framebuffer did not settle after the authentic READY boundary",
      });
      const finderColorDominance = await guestColorDominance(vmId);
      if (finderColorDominance.blue <= finderColorDominance.red) {
        throw new Error(`Guest Finder blue/red channel regression: ${JSON.stringify(finderColorDominance)}`);
      }

      const interactionPrefs = fs.readFileSync(path.join(library, vmId, "prefs"), "utf8");
      const interactionProfile = readManifest(library)[0];
      const nativeAtiGraphics = Boolean(interactionProfile.ati_graphics || interactionProfile.r100_graphics);
      const followsWindowSize = !interactionProfile.r100_graphics && /^dynamic_resize true$/m.test(interactionPrefs);
      if (phase === "ati-resize" && (!readManifest(library)[0]?.ati_graphics || !followsWindowSize)) {
        throw new Error("ATI resize acceptance requires persisted Rage128Ps and Follow Window Size On");
      }
      if (phase === "standard-resize" && (nativeAtiGraphics || !followsWindowSize)) {
        throw new Error("Standard resize acceptance requires persisted Default Display and Follow On");
      }
      const resizePolicy = followsWindowSize ? "guest-mode-change" : "scale-existing-framebuffer";
      const preferredManualSize = manualResizeSize(phase, process.env.NS_TEST_RESIZE_MANUAL_SIZE, nativeAtiGraphics);
      if (process.env.NS_TEST_RESIZE_MANUAL_SIZE !== undefined && process.env.NS_TEST_RESIZE_SKIP_MANUAL_ALTERNATIVE === "1") {
        throw new Error("Manual size override cannot be combined with skipping its witness");
      }
      const resizeConfirmations: unknown[] = [];
      const resizeStatus = async () => browser.execute(async (id) => {
        const tauri = window as unknown as { __TAURI_INTERNALS__: {
          invoke: (command: string, args: object) => Promise<string> } };
        return JSON.parse(await tauri.__TAURI_INTERNALS__.invoke("rpc_display_resize", {
          id, action: 0, ticket: 0, width: 0, height: 0,
        })) as { sequence: number; phase: string; targetWidth: number; targetHeight: number;
          currentWidth?: number; currentHeight?: number; allChoices?: boolean;
          queueMs: number | null; beginMs: number | null; setMs: number | null;
          deferredMs: number | null; endMs: number | null;
          choices: Array<{ width: number; height: number; bits: number }>; };
      }, vmId);

      interface Sdl3GeometrySnapshot {
        intrinsicWidth: number;
        intrinsicHeight: number;
        windowWidth: number;
        windowHeight: number;
        windowX: number;
        windowY: number;
        fullscreen: boolean;
        presentFrames: number;
      }
      const liveSdl3Geometry = async (): Promise<Sdl3GeometrySnapshot> => {
        const frame = await captureSdl3FramePixels(vmId);
        const win = await sdl3WindowFrame(vmId);
        const stats = await readSdl3Stats(vmId);
        return {
          intrinsicWidth: frame.width,
          intrinsicHeight: frame.height,
          windowWidth: win.width,
          windowHeight: win.height,
          windowX: win.x,
          windowY: win.y,
          fullscreen: win.fullscreen,
          presentFrames: stats.presentFrames ?? 0,
        };
      };
      const triggerSdl3WindowResize = async (width: number, height: number) => {
        const win = await sdl3WindowFrame(vmId);
        await setSdl3WindowFrame(vmId, { x: win.x, y: win.y, width, height, setPos: false });
        await emitSdl3ResizeRequested(vmId, width, height);
      };

      const resizeMeasurements: Array<{
        window: { width: number; height: number };
        layout: unknown;
        geometry: Sdl3GeometrySnapshot;
        livePixMap?: { row: string; width: number; height: number; bits: number } | null;
      }> = [];
      const resizeObservations: unknown[] = [];
      const recordResizeObservation = async (boundary: string, requested: { width: number; height: number }) => {
        const geometry = await liveSdl3Geometry();
        const receipt = { boundary, requested, geometry };
        resizeObservations.push(receipt);
        fs.writeFileSync(path.join(artifacts, "console-resize-observations.json"),
          JSON.stringify(resizeObservations, null, 2));
        console.log(`[resize-observation] ${JSON.stringify(receipt)}`);
        return receipt;
      };
      const initialGeometry = await liveSdl3Geometry();
      const CONSOLE_MIN_WIDTH = 680;
      const CONSOLE_MIN_HEIGHT = 520;
      const workArea = await browser.execute(() => ({
        width: window.screen.availWidth,
        height: window.screen.availHeight,
      }));
      const bounded = (wanted: number, available: number, minimum: number) =>
        Math.max(Math.min(wanted, available), minimum);
      if (followsWindowSize && phase !== "ati-resize" && (workArea.height < 768 || workArea.width < 1024)) {
        throw new Error(
          `Host work area ${workArea.width}x${workArea.height} is too small for the resize sweep: ` +
          "below 1024x768, NSDisplayNearestMode collapses 1250x950 to the 800x600 startup resolution",
        );
      }
      const resizeSequence = phase === "standard-resize" ? [
        // The Mac starts at its Startup Resolution (800x600), and 900x800 also selects 800x600,
        // so a first step to 900x800 would offer nothing to confirm. Start larger instead; each
        // step differs from its neighbours and the last matches the ATI sweep.
        { width: bounded(1150, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(950, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: bounded(900, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(800, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: CONSOLE_MIN_WIDTH, height: CONSOLE_MIN_HEIGHT },
        { width: bounded(1150, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(950, workArea.height, CONSOLE_MIN_HEIGHT) },
      ] : phase === "ati-resize" ? [
        { width: bounded(900, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(800, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: bounded(1150, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(950, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: bounded(900, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(800, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: bounded(1150, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(950, workArea.height, CONSOLE_MIN_HEIGHT) },
      ] : [
        // Follow Window Size picks the LARGEST catalogue mode that fits (NSDisplayNearestMode),
        // and every step below must change the guest framebuffer. After #304 the Mac starts at
        // 800x600 (which 900x800 also selects), so start at 1250x950 (1152x900 when availHeight
        // >= 900, 1152x768 for 768..899; distinct from both 800x600 and the 1280x720 manual
        // choice), then step through 900x800 -> 680x520 (640x480) -> 900x800. Host work areas
        // below 1024x768 fail fast above because 1250x950 would collapse to 800x600.
        { width: bounded(1250, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(950, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: bounded(900, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(800, workArea.height, CONSOLE_MIN_HEIGHT) },
        { width: CONSOLE_MIN_WIDTH, height: CONSOLE_MIN_HEIGHT },
        { width: bounded(900, workArea.width, CONSOLE_MIN_WIDTH), height: bounded(800, workArea.height, CONSOLE_MIN_HEIGHT) },
      ];
      console.log(`[resize] work area ${workArea.width}x${workArea.height}, sweep ` +
        JSON.stringify(resizeSequence));
      for (const size of resizeSequence) {
        const beforeResize = await liveSdl3Geometry();
        await recordResizeObservation("before", size);
        const resizeTransactionOffset = activeLogText().length;
        let confirmedResize: { sequence: number; targetWidth: number; targetHeight: number } | null = null;
        await triggerSdl3WindowResize(size.width, size.height);
        await browser.pause(750);
        await recordResizeObservation("after-native-resize", size);
        if (followsWindowSize) {
          await waitForFreshDisplayed("#console-resize-confirm", { timeout: 30_000 });
          const proposal = await resizeStatus();
          if (proposal.phase !== "ready") throw new Error(`No read-only resize proposal: ${JSON.stringify(proposal)}`);
          if (["ati-resize", "standard-resize"].includes(phase) && resizeConfirmations.length === 0) {
            await freshClick('#console-resize-confirm [data-modal="cancel"]');
            await browser.waitUntil(async () => (await resizeStatus()).phase === "cancelled",
              { timeout: 5000, interval: 100, timeoutMsg: "Cancel did not remove the pending resize" });
            const afterCancel = await liveSdl3Geometry();
            if (afterCancel.intrinsicWidth !== beforeResize.intrinsicWidth ||
                afterCancel.intrinsicHeight !== beforeResize.intrinsicHeight ||
                activeLogText().slice(resizeTransactionOffset).includes("stage=begin-configure")) {
              throw new Error("Cancelling a resolution proposal changed the guest");
            }
            resizeConfirmations.push({ decision: "cancel", proposal, afterCancel });
            await triggerSdl3WindowResize(size.width - 8, size.height);
            await triggerSdl3WindowResize(size.width, size.height);
            await waitForFreshDisplayed("#console-resize-confirm", { timeout: 30_000 });
            if ((await resizeStatus()).sequence === proposal.sequence) throw new Error("Cancelled resize ticket was reused");
          }
          if (resizeMeasurements.length === 0) {
            const previousTicket = (await resizeStatus()).sequence;
            await freshClick('#console-resize-confirm [data-modal="browse"]');
            await waitForFreshDisplayed("#resolution-choice", { timeout: 30_000 });
            const catalogue = await resizeStatus();
            if (!catalogue.allChoices || catalogue.sequence === previousTicket || catalogue.choices.length < 2) {
              throw new Error("Browse did not publish fresh validated alternatives");
            }
            const currentIndex = catalogue.choices.findIndex((c: { width: number; height: number }) =>
              c.width === catalogue.currentWidth && c.height === catalogue.currentHeight);
            if (currentIndex < 0) throw new Error("Current geometry is missing from explicit choices");
            await browser.saveScreenshot(path.join(artifacts, "resolution-choices.png"));
            await browser.execute((index) => {
              const select = document.querySelector<HTMLSelectElement>("#resolution-choice");
              if (!select) throw new Error("Resolution selector is absent");
              select.value = String(index);
              select.dispatchEvent(new Event("change", { bubbles: true }));
            }, currentIndex);
            await freshClick('#console-resize-confirm [data-modal="resize"]');
            await browser.waitUntil(async () => (await resizeStatus()).phase === "unchanged",
              { timeout: 5000, timeoutMsg: "Selecting the current mode should perform no transaction" });
            resizeConfirmations.push({ decision: "keep-selected-current", catalogue });
            await triggerSdl3WindowResize(size.width - 8, size.height);
            await triggerSdl3WindowResize(size.width, size.height);
            await waitForFreshDisplayed("#console-resize-confirm", { timeout: 30_000 });
          }
          if (resizeMeasurements.length === 0 && process.env.NS_TEST_RESIZE_SKIP_MANUAL_ALTERNATIVE !== "1") {
            await freshClick('#console-resize-confirm [data-modal="browse"]');
            await waitForFreshDisplayed("#resolution-choice", { timeout: 30_000 });
            const choices = await resizeStatus();
            const preferred = preferredManualSize;
            const { index, selected } = offeredManualResizeChoice(choices.choices, preferred);
            await browser.execute((index) => {
              const select = document.querySelector<HTMLSelectElement>("#resolution-choice");
              if (!select) throw new Error("Manual size selector is missing");
              select.value = String(index);
              select.dispatchEvent(new Event("change", { bubbles: true }));
            }, index);
            const windowBefore = await sdl3WindowFrame(vmId);
            const manualOffset = activeLogText().length;
            await freshClick('#console-resize-confirm [data-modal="resize"]');
            const manualTiming = () => activeLogText().slice(manualOffset).split("\n").find((line) =>
              line.startsWith(`[RESIZE-TIMING] ticket=${choices.sequence} `) && line.endsWith("error=0"));
            await browser.waitUntil(async () => Boolean(manualTiming()),
              { timeout: 30_000, interval: 100, timeoutMsg: "Manual size did not complete genuine End" });
            await recordResizeObservation("manual-genuine-end", size);
            await browser.waitUntil(async () => {
              const g = await captureSdl3FramePixels(vmId);
              return g.width === preferred.width && g.height === preferred.height;
            }, { timeout: 5000, timeoutMsg: "Manual size did not reach the intrinsic framebuffer" });
            await browser.pause(1250);
            const windowAfter = await sdl3WindowFrame(vmId);
            if (Math.abs(windowBefore.width - windowAfter.width) > 2 || Math.abs(windowBefore.height - windowAfter.height) > 2) {
              throw new Error(`Manual choice moved SDL3 window unexpectedly: ${JSON.stringify({ windowBefore, windowAfter })}`);
            }
            expect(await $("#console-resize-confirm").isExisting()).toBe(false);
            const sample = await captureSdl3FramePixels(vmId, { includePng: true });
            const diversity = inspectRgbaDiversity(sample.rgba);
            const colorDominance = rgbaColorDominance(sample.rgba);
            if (sample.pngBase64) {
              fs.writeFileSync(path.join(artifacts, "manual-choice-raw.png"), Buffer.from(sample.pngBase64, "base64"));
            }
            await browser.saveScreenshot(path.join(artifacts, "manual-choice-visible.png"));
            const pixMapRows = activeLogText().slice(manualOffset).split("\n").filter((line) => line.includes("[ATI-MODE] live PixMap:"));
            const liveRow = pixMapRows.at(-1) ?? "";
            const liveMatch = /guest=(\d+)x(\d+)x(\d+)/.exec(liveRow);
            const livePixMap = liveMatch ? { row: liveRow, width: Number(liveMatch[1]), height: Number(liveMatch[2]), bits: Number(liveMatch[3]) } : null;
            const manualWitness = {
              scope: "immutable qualification fixture blue wallpaper; raw decoded SHM pixels",
              selected,
              livePixMap,
              width: sample.width,
              height: sample.height,
              colors: diversity.distinctColors,
              blue: colorDominance.blue,
              red: colorDominance.red,
              windowBefore,
              windowAfter,
              limit: "Large manual modes may exceed the host viewport. Later smaller modes may retain this depth; no return-to-32-bit claim.",
            };
            fs.writeFileSync(path.join(artifacts, "manual-choice-frame.json"), JSON.stringify(manualWitness, null, 2));
            if (sample.width !== preferred.width || sample.height !== preferred.height || !diversity.hasPixels || colorDominance.blue <= colorDominance.red) {
              throw new Error(`Manual mode did not paint the qualified fixture: ${JSON.stringify(manualWitness)}`);
            }
            if (nativeAtiGraphics && (!livePixMap || livePixMap.width !== selected.width || livePixMap.height !== selected.height || livePixMap.bits !== selected.bits)) {
              throw new Error(`Manual mode depth lacks a matching live PixMap: ${JSON.stringify(manualWitness)}`);
            }
            resizeConfirmations.push({ decision: "manual-other-size", offered: choices, selected, manualWitness,
              windowBefore, windowAfter, timingRow: manualTiming() });
            await triggerSdl3WindowResize(size.width - 8, size.height);
            await triggerSdl3WindowResize(size.width, size.height);
            await waitForFreshDisplayed("#console-resize-confirm", { timeout: 30_000 });
          }
          const accepted = await resizeStatus();
          confirmedResize = accepted;
          const acceptedAt = Date.now();
          await freshClick('#console-resize-confirm [data-modal="resize"]');
          await waitForFreshDisplayed(".console-resize-status:not(.console-resize-status--planning)", { timeout: 5000 });
          const polls: { startMs: number; durationMs: number; sequence: number; phase: string }[] = [];
          try {
            await browser.waitUntil(async () => {
              const start = Date.now();
              const status = await resizeStatus();
              polls.push({ startMs: start - acceptedAt, durationMs: Date.now() - start,
                sequence: status.sequence, phase: status.phase });
              return status.sequence === accepted.sequence && status.phase === "deferred";
            }, { timeout: 15_000, interval: 100, timeoutMsg: "Confirmed resize did not expose its deferred interval" });
          } finally {
            // Save the last observed phase even when the test never reaches genuine End.
            fs.writeFileSync(path.join(artifacts, `resize-polls-${accepted.sequence}.json`), JSON.stringify(polls));
          }
          await waitForFreshDisplayed(".console-resize-status:not(.console-resize-status--planning)", { timeout: 3000 });
          await browser.saveScreenshot(path.join(artifacts, `resize-progress-${resizeMeasurements.length}.png`));
          const timingRow = () => activeLogText().slice(resizeTransactionOffset).split("\n").find((line) =>
            line.startsWith(`[RESIZE-TIMING] ticket=${accepted.sequence} `) && line.endsWith("error=0"));
          await browser.waitUntil(async () => Boolean(timingRow()),
            { timeout: 30_000, interval: 100, timeoutMsg: "Confirmed resize did not reach genuine End" });
          resizeConfirmations.push({ decision: "change", accepted, timingRow: timingRow(), wallMs: Date.now() - acceptedAt });
          await browser.waitUntil(async () => !(await (await $(".console-resize-status")).isExisting()),
            { timeout: 5000, timeoutMsg: "Progress remained after the completed transaction" });
        }
        await browser.waitUntil(async () => {
          const geometry = await liveSdl3Geometry();
          if (geometry.intrinsicWidth <= 0 || geometry.intrinsicHeight <= 0) return false;
          if (followsWindowSize) {
            return geometry.intrinsicWidth !== beforeResize.intrinsicWidth
              || geometry.intrinsicHeight !== beforeResize.intrinsicHeight;
          }
          return geometry.intrinsicWidth === initialGeometry.intrinsicWidth
            && geometry.intrinsicHeight === initialGeometry.intrinsicHeight
            && Math.abs(geometry.windowWidth - size.width) <= 16;
        }, {
          timeout: 20_000,
          interval: 100,
          timeoutMsg: `SDL3 framebuffer did not settle after ${size.width}x${size.height} resize`,
        }).catch(async () => {
          const geometry = await liveSdl3Geometry();
          const receipt = await recordResizeObservation("failure", size);
          await browser.saveScreenshot(path.join(artifacts, "console-resize-failure.png"));
          throw new Error(
            `SDL3 framebuffer did not settle after ${size.width}x${size.height} resize: ` +
            `resizePolicy=${resizePolicy} geometry=${JSON.stringify(geometry)} ` +
            `currentObservation=${JSON.stringify(receipt)} ` +
            `(earlier sizes in this run: ${JSON.stringify(resizeMeasurements)})`,
          );
        });
        await recordResizeObservation("settled", size);
        if (["ati-resize", "standard-resize"].includes(phase)) {
          await browser.waitUntil(async () => {
            const tail = activeLogText().slice(resizeTransactionOffset);
            if (phase === "standard-resize") {
              if (!confirmedResize) return false;
              const expected = confirmedResize;
              const geometry = await liveSdl3Geometry();
              return geometry.intrinsicWidth === expected.targetWidth
                && geometry.intrinsicHeight === expected.targetHeight
                && tail.split("\n").some((line) => line.startsWith("[RESIZE-CONFIRMED] ")
                  && line.includes(` -> ${expected.targetWidth}x${expected.targetHeight} id=`)
                  && line.endsWith(` confirmed=${expected.sequence}`))
                && tail.split("\n").some((line) => line.startsWith(`[RESIZE-TIMING] ticket=${expected.sequence} `)
                  && line.endsWith("error=0"));
            }
            const begin = tail.lastIndexOf("[ATI-RESIZE] window=");
            if (begin < 0) return false;
            const transaction = tail.slice(begin);
            const geometry = await liveSdl3Geometry();
            return transaction.includes(` -> ${geometry.intrinsicWidth}x${geometry.intrinsicHeight} id=`)
              && transaction.includes("[RESIZE] stage=end-return osErr=0")
              && transaction.includes("[RESIZE] native ATI transaction complete");
          }, { timeout: 20_000, interval: 100,
            timeoutMsg: "Current resize did not complete genuine Display Manager End" });
          const presentedFrame = await captureSdl3FramePixels(vmId);
          const presentedDiversity = inspectRgbaDiversity(presentedFrame.rgba);
          const statsAfterResize = await readSdl3Stats(vmId);
          expect(presentedDiversity.hasPixels).toBe(true);
          expect(statsAfterResize.presentFrames).toBeGreaterThan(beforeResize.presentFrames);
        }

        if (process.env.NS_TEST_CONTROL_STRIP_REOPEN === "1" && resizeMeasurements.length === 0) {
          const captureStrip = async (name: string) => {
            const captured = await captureSdl3FramePixels(vmId, { includePng: true });
            if (!captured.pngBase64) throw new Error("No live Control Strip SHM PNG framebuffer");
            const frame = path.join(artifacts, `${name}-raw.png`);
            fs.writeFileSync(frame, Buffer.from(captured.pngBase64, "base64"));
            const result = spawnSync(path.resolve("../SheepShaver/e2e/.venv/bin/python"), [
              path.resolve("../SheepShaver/e2e/control_strip_frame.py"), "--frame", frame, "--prefix", path.join(artifacts, name),
            ], { encoding: "utf8", timeout: 10_000 });
            if (result.status !== 0) throw new Error(`Control Strip observation failed: ${result.stderr}`);
            const observed = JSON.parse(result.stdout) as { width: number; height: number; greyPixels: number; largestComponent: number; rightmost: number | null; bodySha256: string };
            fs.writeFileSync(path.join(artifacts, `${name}.json`), JSON.stringify(observed, null, 2));
            return observed;
          };
          const clickGuest = async (x: number, y: number) => {
            await clickGuestCoordinate(vmId, x, y);
            await browser.pause(300);
            const current = await captureSdl3FramePixels(vmId);
            await sendSdl3Pointer(vmId, Math.round(current.width / 2), 80);
          };
          const expanded = await captureStrip("control-strip-expanded");
          if (expanded.width !== 832 || expanded.height !== 624 || expanded.greyPixels < 2000 || expanded.largestComponent < 400 || expanded.rightmost === null) {
            throw new Error(`Stock 832x624 expanded strip is not established: ${JSON.stringify(expanded)}`);
          }
          await clickGuest(expanded.rightmost - 4, expanded.height - 12);
          let collapsed = expanded;
          let lastHash = "";
          let stable = 0;
          let attempt = 0;
          await browser.waitUntil(async () => {
            collapsed = await captureStrip(`control-strip-collapsed-${attempt++}`);
            const shape = collapsed.greyPixels < expanded.greyPixels * 0.35 && collapsed.largestComponent <= 64 && collapsed.rightmost !== null;
            stable = shape && collapsed.bodySha256 === lastHash ? stable + 1 : 0;
            lastHash = collapsed.bodySha256;
            return stable >= 2;
          }, { timeout: 8000, interval: 200, timeoutMsg: "Control Strip tab did not produce a stable collapsed footprint" });
          await clickGuest(collapsed.rightmost! - 4, collapsed.height - 12);
          let reopened = expanded;
          attempt = 0;
          await browser.waitUntil(async () => {
            reopened = await captureStrip(`control-strip-reopened-${attempt++}`);
            return reopened.greyPixels >= expanded.greyPixels * 0.85 && reopened.largestComponent >= expanded.largestComponent * 0.9;
          }, { timeout: 8000, interval: 200, timeoutMsg: "Control Strip did not redraw after reopening" });
          fs.writeFileSync(path.join(artifacts, "control-strip-toggle.json"), JSON.stringify({
            scope: "stock-grey footprint only; icon correctness requires separate pixel/producer comparison",
            expanded, collapsed, reopened, bodyIdentical: expanded.bodySha256 === reopened.bodySha256,
          }, null, 2));
        }

        const resizedFrame = await captureSdl3FramePixels(vmId);
        const layout = {
          frame: { w: resizedFrame.width, h: resizedFrame.height },
          colours: inspectRgbaDiversity(resizedFrame.rgba).distinctColors,
        };
        const resizedGeometry = await liveSdl3Geometry();
        console.log(`[resize] window=${size.width}x${size.height} layout=${JSON.stringify(layout)} presentFrames=${resizedGeometry.presentFrames}`);
        const liveRow = activeLogText().slice(resizeTransactionOffset).split("\n")
          .filter((line) => line.includes("[ATI-MODE] live PixMap:")).at(-1) ?? "";
        const liveMatch = /guest=(\d+)x(\d+)x(\d+)/.exec(liveRow);
        const livePixMap = liveMatch ? { row: liveRow, width: Number(liveMatch[1]), height: Number(liveMatch[2]), bits: Number(liveMatch[3]) } : null;
        if (nativeAtiGraphics && followsWindowSize && (!livePixMap || livePixMap.width !== resizedGeometry.intrinsicWidth || livePixMap.height !== resizedGeometry.intrinsicHeight)) {
          throw new Error("Resized native framebuffer lacks a fresh matching live PixMap depth");
        }
        console.log(`[resize-depth] native=${nativeAtiGraphics} actual=${JSON.stringify(livePixMap)}; smaller geometry may retain the selected depth`);
        resizeMeasurements.push({ window: size, layout, geometry: resizedGeometry, livePixMap });
        await browser.pause(1_000);
      }
      const framebufferSizes = new Set([
        `${initialGeometry.intrinsicWidth}x${initialGeometry.intrinsicHeight}`,
        ...resizeMeasurements.map(({ geometry }) => `${geometry.intrinsicWidth}x${geometry.intrinsicHeight}`),
      ]);
      if (followsWindowSize && framebufferSizes.size < 2) {
        throw new Error(`Follow Window Size never changed the guest framebuffer: ${JSON.stringify(resizeMeasurements)}`);
      }
      if (!followsWindowSize) {
        if (framebufferSizes.size !== 1) throw new Error("Scale-only Console changed the intrinsic guest mode");
        const windowSizes = new Set(resizeMeasurements.map(({ geometry }) =>
          `${geometry.windowWidth}x${geometry.windowHeight}`));
        if (windowSizes.size < 2) {
          throw new Error(`Scale-only Console never changed its native window size: ${JSON.stringify(resizeMeasurements)}`);
        }
      }
      await browser.saveScreenshot(path.join(artifacts, "webview-console-resized.png"));

      if (!interactionUiDump) throw new Error("Pacing Desktop has no owned UI dump directory");
      await establishPacingDesktop(vmId, interactionUiDump, artifacts);

      // Re-establish pointer delivery after the resize sweep and settle desktop before pacing.
      const settledGeometry = await liveSdl3Geometry();
      await sendSdl3Pointer(vmId, 8, 8);
      await sendSdl3Pointer(vmId, Math.round(settledGeometry.intrinsicWidth * 0.5), Math.round(settledGeometry.intrinsicHeight * 0.5));
      await browser.pause(3_000);
      await browser.waitUntil(async () => activeLogText().includes("[READY] desktop settled"), {
        timeout: 180_000,
        interval: 500,
        timeoutMsg: "Guest never reported [READY] desktop settled (a disk repair after an "
          + "unclean shutdown can hold the boot on a confirmation dialog)",
      });
      await browser.waitUntil(async () => {
        const current = await captureSdl3FramePixels(vmId);
        return inspectRgbaDiversity(current.rgba).distinctColors >= 24;
      }, {
        timeout: 60_000,
        interval: 250,
        timeoutMsg: "Guest reported [READY] but the SDL3 framebuffer shows a uniform surface",
      });

      const currentGuestFrame = await captureSdl3FramePixels(vmId);
      const dragY = Math.round(currentGuestFrame.height * 0.5);
      const dragStartX = Math.round(currentGuestFrame.width * 0.15);
      const dragStepX = Math.max(1, Math.round(currentGuestFrame.width * 0.7 / 30));
      const controlY = Math.min(currentGuestFrame.height - 20, Math.round(dragY + currentGuestFrame.height * 0.08));
      const controlEndX = dragStartX + 20 * dragStepX;
      if (controlY <= dragY || controlEndX <= dragStartX) throw new Error("Untimed drag has no selection area");

      const cropBox640: [number, number, number, number] = [
        Math.max(0, Math.floor((dragStartX - 4) * 640 / currentGuestFrame.width)),
        Math.max(0, Math.floor((dragY - 4) * 480 / currentGuestFrame.height)),
        Math.min(640, Math.ceil((controlEndX + 4) * 640 / currentGuestFrame.width)),
        Math.min(480, Math.ceil((controlY + 4) * 480 / currentGuestFrame.height)),
      ];

      await sendSdl3Pointer(vmId, dragStartX, dragY);
      await browser.pause(3_000);
      await clickGuestCoordinate(vmId, dragStartX, dragY);
      await browser.pause(700);

      const controlSignature = async (capture = false) => {
        const sample = await captureSdl3FramePixels(vmId, { cropBox640, includePng: capture });
        return {
          width: sample.cropWidth ?? sample.width,
          height: sample.cropHeight ?? sample.height,
          left: cropBox640[0],
          top: cropBox640[1],
          hash: sample.rgba.length > 0 ? rgbaSignatureHex(sample.rgba) : "",
          png: sample.pngBase64,
        };
      };
      const saveControlCrop = async (cropPhase: string) => {
        const result = await controlSignature(true);
        if (result.png) {
          fs.writeFileSync(path.join(artifacts, `console-pacing-control-${cropPhase}-crop.png`), Buffer.from(result.png, "base64"));
        }
        const { png: _png, ...metadata } = result;
        fs.writeFileSync(path.join(artifacts, `console-pacing-control-${cropPhase}-crop.json`), JSON.stringify(metadata, null, 2));
        return metadata;
      };
      const standardControlTolerance = phase === "standard-resize" && !nativeAtiGraphics;
      const compareStandardControl = (sampleName: string) => {
        const cropPath = (name: string, extension: string) =>
          path.join(artifacts, `console-pacing-control-${name}-crop.${extension}`);
        const checked = spawnSync(path.resolve("../SheepShaver/e2e/.venv/bin/python"), [
          path.resolve("../SheepShaver/e2e/check_console_control_restoration.py"),
          "--baseline", cropPath("baseline", "png"), "--held", cropPath("held", "png"),
          "--sample", cropPath(sampleName, "png"),
          "--baseline-metadata", cropPath("baseline", "json"),
          "--held-metadata", cropPath("held", "json"),
          "--sample-metadata", cropPath(sampleName, "json"),
        ], { encoding: "utf8", timeout: 10_000 });
        fs.writeFileSync(path.join(artifacts, `console-pacing-control-${sampleName}-comparison.json`),
          checked.stdout || JSON.stringify({ status: "FAIL", error: checked.stderr || String(checked.error) }));
        const receipt = JSON.parse(checked.stdout || "{}") as {
          controlQualified?: boolean; restored?: boolean; held?: { over32Fraction?: number };
        };
        if ((checked.status !== 0 && checked.status !== 1) || receipt.controlQualified !== true) {
          throw new Error(`Unqualified Standard Console restoration control: ${checked.stdout || checked.stderr}`);
        }
        return { ...receipt, exitStatus: checked.status };
      };
      const controlBaseline = await saveControlCrop("baseline");
      if (!controlBaseline.hash || controlBaseline.width <= 8 || controlBaseline.height <= 8) {
        throw new Error("Untimed drag has no valid guest-pixel selection crop");
      }
      let heldControl: Awaited<ReturnType<typeof controlSignature>> | undefined;
      try {
        await sendSdl3Pointer(vmId, dragStartX, dragY);
        await sendSdl3Button(vmId, 0, true);
        for (let step = 1; step <= 5; step += 1) {
          await sendSdl3Pointer(
            vmId,
            dragStartX + Math.round((controlEndX - dragStartX) * step / 5),
            dragY + Math.round((controlY - dragY) * step / 5),
          );
          await browser.pause(100);
        }
        await browser.waitUntil(async () => {
          heldControl = await controlSignature();
          return Boolean(heldControl.hash) && heldControl.width === controlBaseline.width
            && heldControl.height === controlBaseline.height && heldControl.hash !== controlBaseline.hash;
        }, { timeout: 5_000, interval: 100, timeoutMsg: "Untimed Desktop drag produced no guest drawing" });
        await browser.saveScreenshot(path.join(artifacts, "console-pacing-control-held.png"));
      } finally {
        try {
          await browser.saveScreenshot(path.join(artifacts, "console-pacing-control-held-final.png"));
          await saveControlCrop("held");
        } finally {
          await sendSdl3Button(vmId, 0, false).catch(() => {});
          fs.writeFileSync(path.join(artifacts, "console-pacing-control.json"), JSON.stringify({
            baseline: controlBaseline, held: heldControl, dragStartX, dragY,
            endX: controlEndX, endY: controlY,
            limit: "A selection-region pixel change proves drawing; the held screenshot identifies the actual workload",
          }, null, 2));
        }
      }
      if (standardControlTolerance) {
        const witness = compareStandardControl("held");
        if (witness.exitStatus !== 1 || witness.restored !== false ||
            (witness.held?.over32Fraction ?? 0) <= 0.01) {
          throw new Error("Held Standard Desktop drawing did not reject the restoration predicate");
        }
      }
      await sendSdl3Pointer(vmId, dragStartX, dragY);
      await browser.pause(3_000);
      await clickGuestCoordinate(vmId, dragStartX, dragY);
      const restorationSamples: Array<{ width: number; height: number; left?: number; top?: number; hash: string; png?: string }> = [];
      try {
        await browser.waitUntil(async () => {
          const sampleName = `restored-${restorationSamples.length}`;
          const restored = standardControlTolerance ? await saveControlCrop(sampleName) : await controlSignature();
          restorationSamples.push(restored);
          const boundedResult = standardControlTolerance ? compareStandardControl(sampleName) : null;
          return restored.width === controlBaseline.width && restored.height === controlBaseline.height
            && (restored.hash === controlBaseline.hash ||
                (standardControlTolerance && boundedResult?.exitStatus === 0 && boundedResult.restored === true));
        }, {
          timeout: 5_000, interval: 100, timeoutMsg: "Untimed Desktop drag did not restore its framebuffer baseline",
        });
      } finally {
        fs.writeFileSync(path.join(artifacts, "console-pacing-control-restoration.json"), JSON.stringify(restorationSamples, null, 2));
        await saveControlCrop("restored-final");
      }

      // 30-step Finder rubber-band workload timed against SHM pixel changes and RPC present_frames.
      const pacingStatsBefore = await readSdl3Stats(vmId);
      const probeBand640: [number, number, number, number] = [
        Math.max(0, Math.floor(dragStartX * 640 / currentGuestFrame.width) - 8),
        Math.max(0, Math.floor(dragY * 480 / currentGuestFrame.height) - 8),
        Math.min(640, Math.ceil((dragStartX + 30 * dragStepX) * 640 / currentGuestFrame.width) + 8),
        Math.min(480, Math.ceil(controlY * 480 / currentGuestFrame.height) + 8),
      ];
      const probeRun = await runSdl3FrameProbe(vmId, dragStartX, dragY, dragStepX, controlY, probeBand640);
      const {
        samples: probeSamples,
        changedAt,
        lastHash: lastProbeHash,
        pacingWorkloadStartedAt,
        pacingWorkloadEndedAt,
        deliveredWaypoints,
      } = probeRun;
      const pacingStatsAfter = await readSdl3Stats(vmId);
      const presentFramesDelta = (pacingStatsAfter.presentFrames ?? 0) - (pacingStatsBefore.presentFrames ?? 0);
      expect(presentFramesDelta).toBeGreaterThan(0);

      const frameProbe = { samples: probeSamples, changedAt, lastHash: lastProbeHash, presentFramesDelta, timing: probeRun.timing };
      fs.writeFileSync(path.join(artifacts, "guest-frame-probe.json"), JSON.stringify(frameProbe, null, 2));
      const workloadChanges = frameProbe.changedAt.filter((value) => value <= pacingWorkloadEndedAt);
      const workloadIntervals = [
        (workloadChanges[0] ?? Number.POSITIVE_INFINITY) - pacingWorkloadStartedAt,
        ...workloadChanges.slice(1).map((value, index) => value - workloadChanges[index]),
        workloadChanges.length > 0
          ? pacingWorkloadEndedAt - workloadChanges[workloadChanges.length - 1]
          : Number.POSITIVE_INFINITY,
      ];
      const maxWorkloadGapMs = Math.max(...workloadIntervals);
      if (frameProbe.samples < 120 || workloadChanges.length < 8 || maxWorkloadGapMs > 1_500) {
        throw new Error(`Guest frame pacing stalled during resize workload: ${JSON.stringify({
          frameProbe, pacingWorkloadStartedAt, pacingWorkloadEndedAt, workloadChanges,
          workloadIntervals, maxWorkloadGapMs, deliveredWaypoints,
        })}`);
      }

      // Establish deselected baseline, verify Command-A + blank-desktop click restoration.
      await clickGuestCoordinate(vmId, 400, 450);
      let deselectedSample = await sampleGuestCanvas(vmId);
      await browser.waitUntil(async () => {
        const currentSample = await sampleGuestCanvas(vmId);
        const stable = guestSampleDifference(deselectedSample, currentSample) < 0.0005;
        deselectedSample = currentSample;
        return stable;
      }, {
        timeout: 5_000,
        interval: 250,
        timeoutMsg: "Finder deselected baseline did not settle",
      });
      const finderBaseline = await sampleGuestCanvas(vmId);
      const finderTraceStart = inputTrace().length;
      const commandStartedAt = Date.now();
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x00]); // Finder Command-A
      let openedSample: number[] = [];
      let visibleResponseMs = 0;
      await browser.waitUntil(async () => {
        openedSample = await sampleGuestCanvas(vmId);
        const changed = guestSampleDifference(finderBaseline, openedSample) > 0.001;
        if (changed && visibleResponseMs === 0) visibleResponseMs = Date.now() - commandStartedAt;
        return changed;
      }, {
        timeout: 15_000,
        interval: 250,
        timeoutMsg: "Command-A produced no localized guest framebuffer response",
      });
      await browser.waitUntil(async () => {
        const trace = inputTrace().slice(finderTraceStart);
        return translatedKeyWasPaired(trace, "37")
          && translatedKeyWasPaired(trace, "00");
      }, {
        timeout: 5_000,
        timeoutMsg: "Command-A framebuffer changed without paired translated input evidence",
      });
      let openedSettledSample = await sampleGuestCanvas(vmId);
      await browser.waitUntil(async () => {
        const currentSample = await sampleGuestCanvas(vmId);
        const stable = guestSampleDifference(openedSettledSample, currentSample) < 0.0005;
        openedSettledSample = currentSample;
        return stable;
      }, {
        timeout: 5_000,
        interval: 250,
        timeoutMsg: "Finder Select All response did not settle",
      });
      await browser.saveScreenshot(path.join(artifacts, "webview-console-finder-command-a.png"));

      const cleanupTraceStart = inputTrace().length;
      await clickGuestCoordinate(vmId, 400, 450);
      await browser.waitUntil(async () => {
        const cleanedSample = await sampleGuestCanvas(vmId);
        return guestSampleDifference(openedSettledSample, cleanedSample) > 0.001
          && guestSampleRestoration(finderBaseline, openedSettledSample, cleanedSample) > 0.8;
      }, {
        timeout: 15_000,
        interval: 250,
        timeoutMsg: "Blank-desktop click did not restore the Select All pixel footprint",
      });
      await browser.waitUntil(async () => {
        const trace = inputTrace().slice(cleanupTraceStart);
        return /(?:SDL|ADB|RPC|VNC) mouse down .*mac=0/.test(trace)
          && /(?:SDL|ADB|RPC|VNC) mouse up .*mac=0/.test(trace);
      }, {
        timeout: 5_000,
        timeoutMsg: "Selection cleanup had no paired translated left-button evidence",
      });
      fs.writeFileSync(path.join(artifacts, "console-interaction.json"), `${JSON.stringify({
        boundary: "host-issued SDL3 RPC Command-A to first sampled guest SHM framebuffer change",
        visibleResponseMs,
        minimumChangedFraction: 0.001,
        startupColorDominance,
        finderColorDominance,
        resizePolicy,
        pointerGrab: { measured: !["ati-resize", "standard-resize"].includes(phase), owner: "console-interaction" },
        nativeAtiGraphics,
        resizeConfirmations,
        manualAlternativeMeasured: resizeConfirmations.some((r) => (r as { decision?: string }).decision === "manual-other-size"),
        resizeMeasurements,
        framePacing: {
          probeSamples: frameProbe.samples,
          changedFrames: frameProbe.changedAt.length,
          presentFramesDelta: frameProbe.presentFramesDelta,
          workloadDurationMs: pacingWorkloadEndedAt,
          workloadChangedFrames: workloadChanges.length,
          maxWorkloadGapMs,
          deliveredWaypoints,
          workload: "30-step non-mutating Finder blank-desktop rubber-band after four SDL3 resizes",
        },
        cleanup: "Paired converged left-click cleared Finder Select All and restored its localized pixel footprint without guest storage mutation",
        setupAssistant: setupAssistantEvidence,
      }, null, 2)}\n`);
    }
    await browser.saveScreenshot(path.join(artifacts, "webview-console-interactive.png"));

    // Verify Lock Resolution toggle and SDL3 native window show/hide recovery actions.
    const lockBtn = '.sdl3-running-panel button[data-action="toggle-sdl3-resolution-lock"]';
    const lockBefore = await $(lockBtn).getAttribute("aria-pressed");
    if (lockBefore !== "true" && lockBefore !== "false") {
      throw new Error(`Lock Resolution has no pressed state: ${String(lockBefore)}`);
    }
    const frameBeforeLock = await captureSdl3FramePixels(vmId);
    await freshClick(lockBtn);
    await browser.waitUntil(async () => (await $(lockBtn).getAttribute("aria-pressed")) === (lockBefore === "true" ? "false" : "true"), {
      timeout: 5000,
      timeoutMsg: "Lock Resolution did not update aria-pressed",
    });
    const frameAfterLock = await captureSdl3FramePixels(vmId);
    if (frameAfterLock.width !== frameBeforeLock.width || frameAfterLock.height !== frameBeforeLock.height) {
      throw new Error("Toggling Lock Resolution unexpectedly changed the guest resolution");
    }
    await browser.saveScreenshot(path.join(artifacts, "webview-console-alternate-scale.png"));
    await freshClick(lockBtn);
    await browser.waitUntil(async () => (await $(lockBtn).getAttribute("aria-pressed")) === lockBefore, {
      timeout: 5000,
      timeoutMsg: "Lock Resolution did not restore aria-pressed",
    });

    await setVmWindowVisibility(vmId, false);
    await browser.waitUntil(async () => consoleLogText().includes("[VIDEO] native fallback window hidden"), {
      timeout: 10_000,
      interval: 100,
      timeoutMsg: "Hide Emulator Window did not complete on the SDL main thread",
    });
    await setVmWindowVisibility(vmId, true);
    await browser.waitUntil(async () => consoleLogText().includes("[VIDEO] native fallback window shown"), {
      timeout: 10_000,
      interval: 100,
      timeoutMsg: "Native Window recovery did not complete on the emulator main thread",
    });
    const recoveredFrame = await captureSdl3FramePixels(vmId);
    if (recoveredFrame.width <= 0 || recoveredFrame.height <= 0) {
      throw new Error("Showing SDL3 console window returned an empty SHM frame");
    }

    if (["console-interaction", "ati-resize", "standard-resize"].includes(phase)) {
      const activeLog = fs.realpathSync(path.join(library, vmId, "last_run.log"));
      const shutdownMarker = "[BOOT] host shutdown requested — ADB Power key down";
      const shutdownMarkersBefore = (activeLogText().match(
        /\[BOOT\] host shutdown requested — ADB Power key down/g,
      ) || []).length;
      await requestSdl3CloseModal(vmId);
      await waitForFreshDisplayed("#console-close-modal");
      await freshClick('button[data-close-decision="shutdown"]');
      await browser.waitUntil(async () => !(await $("#console-close-modal").isExisting()), {
        timeout: 10_000,
        timeoutMsg: "Shut Down & Close did not dismiss close decision modal",
      });
      await focusMacList();
      await browser.waitUntil(async () => (activeLogText().match(
        /\[BOOT\] host shutdown requested — ADB Power key down/g,
      ) || []).length > shutdownMarkersBefore, {
        timeout: 15_000,
        interval: 100,
        timeoutMsg: "Interaction shutdown did not reach SheepShaver's ADB Power-key consumer",
      });
      await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
        timeout: 90_000,
        interval: 250,
        timeoutMsg: "Interaction guest did not complete authentic shutdown",
      });
      expect(fs.realpathSync(path.join(library, vmId, "last_run.log"))).toBe(activeLog);
      const completedTrace = fs.readFileSync(activeLog, "utf8");
      expect(completedTrace).toContain(shutdownMarker);
      expect(completedTrace).toMatch(POWERDOWN_ACK);
      await browser.waitUntil(async () => managedExitEvidence(activeLog, 0) !== null, {
        timeout: 10_000,
        interval: 100,
        timeoutMsg: "Interaction shutdown did not retain the exact successful process exit",
      });
      const shutdownExit = managedExitEvidence(activeLog, 0)!;
      if (completedTrace.includes("mousebus=auto fallback")) {
        throw new Error("Passive SDL3 input incorrectly downgraded mousebus=auto to ADB");
      }
      if (!/\[USB-HID\].*configured=1.*host=\{selected=1 motion=[1-9][0-9]* buttons=[1-9][0-9]*/.test(completedTrace)) {
        throw new Error("Console interaction did not finish on configured native USB HID");
      }
      const evidencePath = path.join(artifacts, "console-interaction.json");
      const evidence = JSON.parse(fs.readFileSync(evidencePath, "utf8"));
      fs.writeFileSync(evidencePath, `${JSON.stringify({
        ...evidence,
        shutdown: {
          consumer: shutdownMarker,
          authenticPowerDown: true,
          dumpComplete: shutdownExit.dumpDone,
          shutdownExit,
          finalProductState: "Stopped",
        },
      }, null, 2)}\n`);
    } else {
      await focusMacList();
      await expect((await libraryVmState())).toHaveText(expect.stringMatching(RUNNING_VM_STATE));
      await shutDownFromLibrary();
      await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
        timeout: 30_000,
        timeoutMsg: "Force Stop did not return the isolated VM to stopped",
      });
    }
  });

  (phase === "install-completion" ? it : it.skip)("ejects the installer and starts the same Mac, with cancellation and failure recovery", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const iso = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_ISO!);
    const artifacts = phaseArtifactRoot(library);
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const vmDir = path.join(library, vmId);
    // This repair path always imports a private copy. It must not be mistaken
    // for a newly installed system, even when the Guest Tools bundle is present.
    expect(manifest[0].system_disk_import).toBeTruthy();
    const seenBeforeRepair = manifest[0].guest_tools_seen;
    const previousLog = fs.realpathSync(path.join(vmDir, "last_run.log"));

    // The runner has authenticated a private installed copy. Select its repair installer
    // through the production command; never forge a boot role in the fixture manifest.
    const selectInstaller = async () => {
      await browser.tauri.switchWindow("main");
      await browser.execute(async (id, installer) => {
        const tauri = window as unknown as { __TAURI_INTERNALS__: {
          invoke: (command: string, args: Record<string, unknown>) => Promise<unknown>;
        } };
        await tauri.__TAURI_INTERNALS__.invoke("locate_native_installer", { id, path: installer });
      }, vmId, iso);
      await browser.refresh();
      await waitForFreshDisplayed(`.vm-row[data-id="${vmId}"]`);
      await freshClick(`.vm-row[data-id="${vmId}"]`);
      expect(readManifest(library)[0].newworld_boot_role).toBe("installer");
      expect(managedEmulatorProcesses(vmDir)).toHaveLength(0);
    };
    const openCompletion = async () => {
      await freshClick('button[data-action="vm-actions"]');
      await freshClick('#context-menu button[data-action="mark-installed"]');
      await waitForFreshDisplayed("#mark-installed-confirm");
      await expect($("#tools-after-install")).not.toExist();
      await expect($("#mark-installed-confirm")).toHaveText(expect.stringContaining("Installation complete?"));
      await expect($('#mark-installed-confirm [data-modal="confirm"]')).toHaveText("Eject CD & Start Mac");
    };
    const confirmCompletion = async () => {
      await openCompletion();
      await freshClick('#mark-installed-confirm [data-modal="confirm"]');
    };

    await selectInstaller();
    const beforeCancel = fs.readFileSync(path.join(library, "vms.json"));
    await openCompletion();
    await freshClick('#mark-installed-confirm [data-modal="cancel"]');
    expect(fs.readFileSync(path.join(library, "vms.json"))).toEqual(beforeCancel);
    expect(managedEmulatorProcesses(vmDir)).toHaveLength(0);

    // Exercise the SAME recovery path as Start, including a durable retry after the error closes.
    await selectInstaller();
    await browser.execute(() => window.dispatchEvent(new Event("ns-ui-test-fail-next-launch")));
    await confirmCompletion();
    await acceptStartupGraphics();
    await waitForFreshDisplayed("#error-modal");
    await expect($("#error-modal")).toHaveText(expect.stringContaining("Start failed"));
    await freshClick('#error-modal [data-modal="cancel"]');
    await expect($("#launch-recovery")).toHaveText(expect.stringContaining("Retry Start"));
    await expect($("#launch-recovery")).toHaveText(expect.stringContaining("Injected asynchronous launch failure"));
    expect(readManifest(library)[0].newworld_boot_role).toBe("target-pending");
    expect(managedEmulatorProcesses(vmDir)).toHaveLength(0);

    await selectInstaller();
    const started = Math.floor(Date.now() / 1000);
    await confirmCompletion();
    await acceptStartupGraphics();
    // No Start click: the completion confirmation alone must launch this exact Mac.
    await browser.waitUntil(() => {
      try {
        const run = readExactManagedLog(vmDir, process.env.NS_SLOT_BINARY);
        return run.identity.log !== previousLog && run.identity.start >= started
          && managedEmulatorProcesses(vmDir).includes(run.identity.emulatorPid);
      } catch { return false; }
    }, { timeout: 60_000, timeoutMsg: "Completion did not publish its own live managed emulator lease" });
    const run = readExactManagedLog(vmDir, process.env.NS_SLOT_BINARY);
    expect(managedEmulatorProcesses(vmDir)).toEqual([run.identity.emulatorPid]);
    await waitForSdl3RunningPanel(vmId);
    expect(await browser.getWindowHandles()).toHaveLength(1);
    await waitForGuestPixels(vmId, 45_000);
    await browser.waitUntil(() => {
      const text = fs.readFileSync(run.identity.log, "utf8");
      return text.includes("[READY] desktop settled") && readManifest(library)[0].newworld_boot_role === "installed";
    }, { timeout: 180_000, timeoutMsg: "Automatic startup did not qualify the installed disk" });
    const bootText = fs.readFileSync(run.identity.log, "utf8");
    expect(bootText).toContain("[SYSV] osVersion=0x0922");
    // #3675: no pinned vm=; [ARCHITECTURE] vm= must agree with the #3451 default policy, and a vm=on launch must show the guest started VM (see vm-policy.ts).
    expect(defaultProductVmFailures(bootText)).toEqual([]);
    const launchPath = path.join(run.identity.run, "launch");
    if (fs.existsSync(launchPath)) {
      const launch = fs.readFileSync(launchPath, "utf8");
      expect(launch).toContain(`NS_M18_ATA_IMAGE=${readManifest(library)[0].system_disk}`);
      expect(launch).not.toContain(`NS_M18_ATAPI_IMAGE=${iso}`);
    }

    const repaired = readManifest(library)[0];
    expect(repaired.guest_tools_seen).toEqual(seenBeforeRepair);
    expect(repaired.runtime_optical_media).toBeFalsy();
    expect(fs.readFileSync(run.identity.log, "utf8")).not.toContain("frontApp='Start Setup'");
    await shutDownFromLibrary("Shut down after automatic installation startup");
    await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
      timeout: 90_000, timeoutMsg: "Automatically started Mac did not shut down authentically",
    });
    await browser.waitUntil(() => managedExitEvidence(run.identity.log, 0) !== null, {
      timeout: 10_000, timeoutMsg: "Automatic startup lacks its exact successful shutdown receipt",
    });
    expect(fs.readFileSync(run.identity.log, "utf8")).toMatch(POWERDOWN_ACK);
    expect(managedEmulatorProcesses(vmDir)).toHaveLength(0);
    fs.writeFileSync(path.join(artifacts, "install-completion.json"), `${JSON.stringify({
      verdict: "PASS", vmId, dialogCancelPreservedManifest: true, graphicsCancelLeftStartAvailable: true,
      asynchronousFailureLeftRecoveryAvailable: true, automaticStart: run.identity,
      systemDiskQualified: true, installerDetached: true, repairSkippedGuestTools: true, shutdown: managedExitEvidence(run.identity.log, 0),
    }, null, 2)}\n`);
  });

  (phase === "unclassic" ? it : it.skip)("opens Software Center and Firefox from the new Mac's UnClassic volume", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = phaseArtifactRoot(library);
    const dump = path.join(artifacts, "unclassic-ui");
    fs.mkdirSync(dump, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const [mac] = manifest;
    expect(mac.newworld_boot_role).toBe("installed");
    expect(mac.unclassic?.enabled).toBe(true);
    const vmId = mac.id;
    const vmDir = path.join(library, vmId);
    await focusMacList();
    await freshClick(`button[data-action="settings"][data-id="${vmId}"]`, { what: "Library Mac Settings button" });
    await focusMacSettings(vmId);
    await freshClick('button[data-action="switch-section"][data-section="unclassic"]', { what: "Mac Settings UnClassic" });
    const original = mac.unclassic.token;
    expect(original).toMatch(/^[a-f0-9]{32}$/);
    expect(await freshSelected("#setting-unclassic")).toBe(true);
    for (const setting of ["off", "on"]) {
      await browser.execute((value: string) => {
        const toggle = document.querySelector<HTMLInputElement>("#setting-unclassic");
        if (!toggle || toggle.disabled) throw new Error("UnClassic setting unavailable");
        toggle.checked = value === "on";
        toggle.dispatchEvent(new Event("change", { bubbles: true }));
      }, setting);
      await browser.waitUntil(() => {
        const saved = readManifest(library)[0].unclassic;
        return saved?.enabled === (setting === "on") && saved.token === original;
      }, { timeout: 10_000, timeoutMsg: `UnClassic switch to ${setting} did not preserve this Mac’s runtime` });
      // The outgoing control already has the requested checked property.
      // Only a fresh render reflects the saved value in the checked attribute.
      await browser.waitUntil(() => browser.execute((value: string) => {
        const field = document.querySelector<HTMLInputElement>("#setting-unclassic");
        return !!field && !field.disabled && field.defaultChecked === (value === "on")
          && field.checked === field.defaultChecked;
      }, setting), { timeout: 10_000 });
    }
    await freshClick('[data-action="back-to-library"]');
    // The closed Settings window can no longer answer an IPC label query.
    await browser.switchToWindow("main");
    await focusMacList();
    await configureVmInputTrace([vmId], dump);
    const started = Math.floor(Date.now() / 1000);
    await startFromLibrary(vmId);
    await acceptStartupGraphics();
    await waitForSdl3RunningPanel(vmId, 180_000);
    await browser.waitUntil(async () => isRunningVmState(await (await libraryVmState()).getText()), { timeout: 15_000 });
    await waitForGuestPixels(vmId, 60_000);

    const { identity } = readExactManagedLog(vmDir, process.env.NS_SLOT_BINARY);
    expect(identity.start).toBeGreaterThanOrEqual(started);
    expect(managedEmulatorProcesses(vmDir)).toContain(identity.emulatorPid);
    const log = () => fs.readFileSync(identity.log, "utf8");
    await browser.waitUntil(() => log().includes("[READY] desktop settled"), {
      timeout: 180_000, interval: 500, timeoutMsg: "UnClassic Mac did not reach Finder",
    });
    expect(log()).toContain("rom=v02.28");
    expect(log()).toContain("[SYSV] osVersion=0x0922");
    expect(defaultProductVmFailures(log())).toEqual([]);
    const appsDisk = path.join(vmDir, "unclassic-apps.dsk");
    expect(fs.existsSync(appsDisk)).toBe(true);
    checkUnclassicDisks(log(), mac.system_disk, appsDisk);
    const runtimeDir = unclassicRuntimeDir(vmDir);
    const uc3Socket = path.join(runtimeDir, "uc3");
    expect(fs.lstatSync(uc3Socket).isSocket()).toBe(true);

    await settleFirstBootSetupAssistant(vmId, dump);
    type App = "Software Center" | "Firefox";
    const front = async (app?: App, closedPtr?: string) => {
      const snapshot = await requestGuestUiSnapshot(dump, 30_000, true);
      const window = snapshot.windows?.find((w) => w.index === snapshot.frontWindowIndex);
      if (!window?.visible || !window.active || window.suspect || window.collapsed || window.isDialog
          || !window.ptr || !/^0x[0-9a-f]{1,8}$/i.test(window.ptr) || !Number(window.ptr) || !window.contentBounds
          || snapshot.modalActive !== false || snapshot.frontWindowIsDialogRecord !== false
          || (closedPtr && snapshot.windows?.some(w => w.ptr === closedPtr))) return undefined;
      // Process Manager must agree with the window before driving either app.
      if (app === "Software Center") {
        if (window.title !== "Software Center" ||
            !qualifiedOwner(snapshot, "Software Center", "4150504c", "55635363")) return undefined;
      } else if (app === "Firefox") {
        const titleOk = window.title === "Firefox" || window.title?.startsWith("Firefox ");
        const procOk = qualifiedOwner(snapshot, "Firefox", "4150504c");
        if (!titleOk || !procOk) return undefined;
      } else if (window.title !== "UnClassic" || !qualifiedFinderOwnsGuest(snapshot)) return undefined;
      return { ...window.contentBounds, ptr: window.ptr, menus: snapshot.menuBar?.menus };
    };
    const openApp = (name: App) => openFromFinder(vmId, dump, name, async () => {
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.escape]);
      await typeGuestText(vmId, name);
      await browser.pause(750); // Finder type-to-select pacing
    });
    const quitApp = async (name: App, ptr: string) => {
      if ((await front(name))?.ptr !== ptr) throw new Error(`${name} lost focus before Quit`);
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x0c]);
      // Software Center yields to Finder for a few ticks during startup.
      // Require repeated ownership after the departing window disappears.
      let stable = 0;
      await browser.waitUntil(async () => {
        stable = await front(undefined, ptr) ? stable + 1 : 0;
        return stable >= 3;
      }, { interval: 400, timeout: 30_000, timeoutMsg: `${name} did not return to Finder` });
    };
    // Finder may restore the volume window. A fresh install can instead
    // show only the desktop, even with the correct slave disk attached.
    if (!await front()) {
      const cursor = await openFromFinder(vmId, dump, "UnClassic", async () => {
        await typeGuestText(vmId, "UnClassic");
        await browser.pause(750); // Finder type-to-select pacing
      }, identity.log);
      await browser.waitUntil(() => /\[APP\] frontApp='Finder'.*title='UnClassic'/.test(log().slice(cursor)),
        { timeout: 30_000, timeoutMsg: "No new UnClassic Finder window after Open" });
    }
    await browser.waitUntil(async () => !!await front(), { timeout: 45_000, timeoutMsg: "UnClassic volume window did not open" });
    await openApp("Software Center");
    const scBounds = await browser.waitUntil(() => front("Software Center"), { timeout: 45_000, timeoutMsg: "Software Center did not open" });
    const frame = await captureSdl3FramePixels(vmId, { targetWidth: 8, targetHeight: 8 });
    const box = (left: number, top: number, right: number, bottom: number): [number, number, number, number] =>
      [left * 640 / frame.width, top * 480 / frame.height, right * 640 / frame.width, bottom * 480 / frame.height];
    // The title, frame and loading message already contain contrasting pixels.
    // Look inside the list below the first row for rendered application entries.
    const scContent = box(scBounds.left + 24, scBounds.top + 102, scBounds.right - 48, scBounds.top + 170);
    await browser.waitUntil(async () => {
      const list = inspectRgbaDiversity(await sampleGuestRegion(vmId, scContent));
      return list.darkest < 80 && list.brightest > 210;
    },
      { timeout: 90_000, timeoutMsg: "Software Center did not render its catalog" });
    const scCapture = await captureSdl3FramePixels(vmId, {
      cropBox640: box(scBounds.left, scBounds.top - 20, scBounds.right, scBounds.bottom), includePng: true,
    });
    if (!scCapture.pngBase64) throw new Error("Missing Software Center evidence");
    fs.writeFileSync(path.join(artifacts, "unclassic-software-center.png"), Buffer.from(scCapture.pngBase64, "base64"));

    // The published volume starts with Software Center alone. Ask it to
    // create shortcuts on this private Mac before selecting Firefox in Finder.
    const current = await front("Software Center");
    const file = current?.menus?.find(menu => menu.title === "File" && menu.enabled === true);
    if (current?.ptr !== scBounds.ptr ||
        !file?.items?.some(item => item.text === "Update Shortcuts" && item.enabled === true && item.cmdKey === "U")) {
      throw new Error("Software Center cannot update shortcuts");
    }
    const updateOffset = log().length;
    await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.command, 0x20]); // File > Update Shortcuts
    await browser.waitUntil(() => {
      const trace = log().slice(updateOffset);
      return translatedKeyWasPaired(trace, "37") && translatedKeyWasPaired(trace, "20");
    }, { timeout: 20_000, timeoutMsg: "Update Shortcuts input was not delivered" });
    await quitApp("Software Center", scBounds.ptr);

    await openApp("Firefox");
    const ffBounds = await browser.waitUntil(() => front("Firefox"), { timeout: 60_000, timeoutMsg: "Firefox shortcut did not open" });
    // The launcher centers a colored icon even on failure. Only sample
    // the tab and navigation rows above the splash and below Mac chrome.
    const ffContent = box(ffBounds.left + 8, ffBounds.top + 8, ffBounds.right - 8, ffBounds.top + 72);
    await browser.waitUntil(async () => inspectRgbaDiversity(await sampleGuestRegion(vmId, ffContent)).hasPixels,
      { timeout: 60_000, timeoutMsg: "Firefox wrapper did not receive Linux pixels" });
    const ffCapture = await captureSdl3FramePixels(vmId, {
      cropBox640: box(ffBounds.left - 4, ffBounds.top - 20, ffBounds.right + 4, ffBounds.bottom + 4), includePng: true,
    });
    if (!ffCapture.pngBase64) throw new Error("Missing Firefox evidence");
    fs.writeFileSync(path.join(artifacts, "unclassic-firefox.png"), Buffer.from(ffCapture.pngBase64, "base64"));
    await quitApp("Firefox", ffBounds.ptr);
    await shutDownFromLibrary("Shut down the UnClassic Mac");
    await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", { timeout: 90_000 });
    await browser.waitUntil(() => managedExitEvidence(identity.log, 0) !== null, { timeout: 10_000 });
    expect(log()).toMatch(POWERDOWN_ACK);
    expect(managedEmulatorProcesses(vmDir)).toHaveLength(0);
    await browser.waitUntil(() => !fs.existsSync(uc3Socket), { timeout: 15_000, timeoutMsg: "UnClassic supervisor socket still present after shutdown" });
    fs.writeFileSync(path.join(artifacts, "unclassic-complete.json"), JSON.stringify({ vmId, started, runtimeDir }));
  });

  (phase === "launch-recovery" ? it : it.skip)("keeps an asynchronous launch failure actionable through Retry", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const vmDir = path.join(library, vmId);

    await focusMacList();
    await browser.execute(() => window.dispatchEvent(new Event("ns-ui-test-fail-next-launch")));
    await freshClick(`button[data-action="launch"][data-id="${vmId}"]`);
    await acceptStartupGraphics();

    // Re-resolve after the wait: the failed launch re-renders the Library.
    await waitForFreshDisplayed("#launch-recovery", { what: "launch recovery panel" });
    const recovery = await $("#launch-recovery");
    await expect(recovery).toHaveText(expect.stringContaining("This Mac could not start."));
    await expect(recovery).toHaveText(expect.stringContaining("Injected asynchronous launch failure"));
    await expect(recovery.$('button[data-action="launch"]')).toHaveText("Retry Start");
    await expect(recovery.$('button[data-action="open-storage-recovery"]')).toHaveText("Review Media");
    expect(await browser.getWindowHandles()).toHaveLength(1);

    // An error is a DIALOG, not a toast (shared/error-modal.ts): red-on-pink at 13px with a
    // faint glyph to dismiss was measured as unreadable by the person who hit it.
    const errorDialog = await $("#error-modal");
    await errorDialog.waitForExist({
      timeout: 10_000,
      timeoutMsg: "An asynchronous launch failure produced no error dialog",
    });
    await expect(errorDialog).toHaveText(expect.stringContaining("Start failed"));
    await freshClick('#error-modal [data-modal="cancel"]', { what: "error dialog dismiss button" });
    await errorDialog.waitForExist({ reverse: true });
    // Dismissing the error must leave the actionable launch recovery alone: it is independent
    // durable Library state, not a second copy of the same message.
    await expect($("#launch-recovery")).toBeDisplayed();

    await freshClick('#launch-recovery button[data-action="launch"]');
    await acceptStartupGraphics();
    await waitForSdl3RunningPanel(vmId);
    await browser.waitUntil(async () => isRunningVmState(await (await libraryVmState()).getText()), {
      timeout: 15_000,
      timeoutMsg: "Retry did not produce one running managed session",
    });
    await browser.waitUntil(() => managedEmulatorProcesses(vmDir).length === 1, {
      // A machine-wide benchmark lease may legitimately hold the private slot
      // wrapper before it publishes emu_pid. Keep the exact-one predicate and
      // bound only that shared-machine coordination delay.
      timeout: 60_000,
      timeoutMsg: "Retry did not publish exactly one live VM-scoped emulator lease",
    });
    const runningPids = managedEmulatorProcesses(vmDir);
    expect(runningPids).toHaveLength(1);
    expect(await browser.getWindowHandles()).toHaveLength(1);
    expect(await $("#launch-recovery").isExisting()).toBe(false);
    expect(await $$(".vm-row")).toHaveLength(1);

    await shutDownFromLibrary();
    // Native confirmation is authoritative when exposed, but WebKit can apply
    // the same confirmed action without surfacing it as a WebDriver alert.
    // In both shapes, the product's Stopped state below is the required result.
    try {
      await browser.getAlertText();
      await browser.acceptAlert();
    } catch {
      // No alert is valid only if the authoritative transition completes.
    }
    await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
      timeout: 30_000,
      timeoutMsg: "Recovered launch did not return to Stopped during exact-session cleanup",
    });
    await browser.waitUntil(() => managedEmulatorProcesses(vmDir).length === 0, {
      timeout: 10_000,
      timeoutMsg: "Recovered managed emulator remained live after Stopped",
    });

    // Publish PASS only after exact-process cleanup. A failed Stop must never
    // leave an internally contradictory success artifact behind.
    fs.writeFileSync(path.join(artifacts, "launch-recovery.json"), `${JSON.stringify({
      verdict: "PASS",
      injectedFailure: "one-shot asynchronous frontend rejection before launch_vm",
      toastDismissed: true,
      recoveryActions: ["Retry Start", "Review Media"],
      runningSessionPids: runningPids,
      consoleTransport: "sdl3",
      applicationWindows: 1,
      cleanup: "Stopped; no live VM-scoped emulator lease",
    }, null, 2)}\n`);
  });

  // #3013 Part 2: a Shut Down that has not powered the Mac off gets a persistent, plain notice and
  // a Force Stop offer; a healthy one gets nothing. The runner pins the guest clock with the
  // declared NS_RTC_EPOCH diagnostic and imports an as-installed copy whose weekly Software Update
  // check fires at that time (`stall`) or does not (`healthy`, NS_SHUTDOWN_STALL_EXPECT).
  (phase === "shutdown-stall" ? it : it.skip)("explains a Shut Down that has not powered the Mac off", async () => {
    const expectStall = process.env.NS_SHUTDOWN_STALL_EXPECT === "stall";
    expect(["stall", "healthy"]).toContain(process.env.NS_SHUTDOWN_STALL_EXPECT);
    expect(process.env.NS_RTC_EPOCH).toMatch(/^\d+$/);
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const vmDir = path.join(library, vmId);
    const ENGINE = "[APP] frontApp='Software Update Engine'";
    const previousLog = fs.realpathSync(path.join(vmDir, "last_run.log"));
    let ownedRun: ReturnType<typeof readExactManagedLog>["identity"] | undefined;
    const noticeInMain = async () => {
      await focusMacList();
      return browser.execute(() => document.querySelector(".shutdown-stall-notice")?.getAttribute("data-shutdown-stall") ?? null);
    };
    const noticeTextMain = async () => {
      await focusMacList();
      return browser.execute(() => (document.querySelector(".shutdown-stall-notice") as HTMLElement | null)?.innerText ?? "");
    };
    const evidence: Record<string, unknown> = { expect: expectStall ? "stall" : "healthy", rtcEpoch: process.env.NS_RTC_EPOCH };
    const startedAt = Date.now();
    let stopped = false;
    try {
      await startFromLibrary(vmId);
      await acceptStartupGraphics();
      await waitForSdl3RunningPanel(vmId);
      await browser.waitUntil(() => {
        let run: ReturnType<typeof readExactManagedLog>;
        try { run = readExactManagedLog(vmDir, process.env.NS_SLOT_BINARY); }
        catch { return false; }
        if (run.identity.log === previousLog || run.identity.start < Math.floor(startedAt / 1000)
            || !managedEmulatorProcesses(vmDir).includes(run.identity.emulatorPid)) return false;
        ownedRun = run.identity;
        return true;
      }, { timeout: 60_000, timeoutMsg: "FATAL-HARNESS: no fresh live shutdown-test lease" });
      const run = ownedRun!;
      evidence.identity = run;
      // Pin the log while the emulator is live. Read the same immutable run path after exit.
      const runLog = () => fs.readFileSync(run.log, "utf8");
      await browser.waitUntil(() => runLog().includes("[READY] desktop settled"), {
        timeout: 240_000, interval: 500, timeoutMsg: "the guest never reached a settled Finder",
      });
      expect(runLog()).toContain("[SYSV] osVersion=0x0922");
      // #3675: no pinned vm=; [ARCHITECTURE] vm= must agree with the #3451 default policy, and a vm=on launch must show the guest started VM (see vm-policy.ts).
      expect(defaultProductVmFailures(runLog())).toEqual([]);
      expect(runLog()).toContain(`[RTC-EPOCH] ARMED NS_RTC_EPOCH=${process.env.NS_RTC_EPOCH} `);
      const readyAt = Date.now();
      evidence.readySeconds = Math.round((readyAt - startedAt) / 100) / 10;
      if (expectStall) {
        // #3709: Software Update Engine runs as a background process; when Finder sits idle at
        // Desktop (e.g. macos922-import-source.dsk), it starts on schedule without tripping
        // SynchIdleTime's [APP] line beforehand, and ShutdownWatch ignores pre-request lines
        // anyway (observing post-request [APP] / [POWER-RECEIPT] samples instead). Wait the same
        // 45 s launch window as the healthy arm unless [APP] already saw it start.
        await browser.waitUntil(async () => runLog().includes(ENGINE), {
          timeout: 45_000, interval: 500,
        }).catch(() => undefined);
        await browser.pause(5_000);
      } else {
        // Long enough for a firing check to have started (20-40 s after Finder when it fires).
        await browser.pause(45_000);
        evidence.engineSeenBeforeRequest = runLog().includes(ENGINE);
        expect(evidence.engineSeenBeforeRequest).toBe(false);
      }
      evidence.secondsAfterReadyAtRequest = Math.round((Date.now() - readyAt) / 100) / 10;
      const requestedAt = Date.now();
      await shutDownFromLibrary("Library Shut Down (shutdown-stall)");
      const kindsSeen: Array<{ t: number; library: string | null }> = [];
      if (expectStall) {
        let early: string | null = null;
        await browser.waitUntil(async () => {
          const t = Math.round((Date.now() - requestedAt) / 100) / 10;
          const lib = await noticeInMain();
          kindsSeen.push({ t, library: lib });
          if (lib && t < 55) early = `${lib} at ${t}s`;
          return lib === "software-update";
        }, { timeout: 130_000, interval: 1_000, timeoutMsg: "no Software Update notice within 130 s of the request" });
        expect(early).toBeNull();
        evidence.noticeSecondsAfterRequest = kindsSeen[kindsSeen.length - 1].t;
        evidence.libraryText = await noticeTextMain();
        expect(String(evidence.libraryText)).toContain("checking for software updates");
        expect(String(evidence.libraryText)).not.toMatch(/\/Users|\/tmp|pid/);
        await focusMacList();
        await browser.saveScreenshot(path.join(artifacts, "shutdown-stall-library.png"));
        expect(managedEmulatorProcesses(vmDir)).toEqual([run.emulatorPid]);
        expect((await (await libraryVmState()).getText()).startsWith("Running")).toBe(true);
        // Force Stop from the notice goes through the existing confirmation.
        await freshClick(`.shutdown-stall-notice button[data-action="force-stop"][data-id="${vmId}"]`, { what: "notice Force Stop" });
        await waitForFreshDisplayed("#force-stop-modal", { timeout: 10_000 });
        evidence.forceStopConfirmationShown = true;
        expect(managedEmulatorProcesses(vmDir)).toEqual([run.emulatorPid]);
        await freshClick('#force-stop-modal [data-modal="force-stop"]', { what: "confirm Force Stop" });
        await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
          timeout: 120_000, interval: 500, timeoutMsg: "Force Stop did not stop the stalled Mac",
        });
        stopped = true;
        evidence.forceStoppedSecondsAfterRequest = Math.round((Date.now() - requestedAt) / 100) / 10;
        expect(await noticeInMain()).toBeNull();
      } else {
        await browser.waitUntil(async () => {
          const t = Math.round((Date.now() - requestedAt) / 100) / 10;
          const lib = await noticeInMain();
          kindsSeen.push({ t, library: lib });
          if (lib) throw new Error(`healthy Shut Down showed the stall notice (${lib}) at ${t}s`);
          return (await (await libraryVmState()).getText()) === "Stopped";
        }, { timeout: 90_000, interval: 500, timeoutMsg: "the healthy Shut Down did not stop the Mac" });
        stopped = true;
        evidence.stoppedSecondsAfterRequest = kindsSeen[kindsSeen.length - 1].t;
        await browser.waitUntil(() => managedExitEvidence(run.log, 0) !== null, {
          timeout: 10_000, timeoutMsg: "Healthy shutdown lacks its exact successful exit receipt",
        });
        evidence.shutdown = managedExitEvidence(run.log, 0);
        const log = runLog();
        evidence.engineSeen = log.includes(ENGINE);
        evidence.powerdownAcknowledged = POWERDOWN_ACK.test(log);
        expect(evidence.powerdownAcknowledged).toBe(true);
      }
      evidence.samples = kindsSeen.length;
      evidence.noticeKindsSeen = [...new Set(kindsSeen.map((k) => k.library).filter(Boolean))];
    } finally {
      if (!stopped) {
        // Never leave the isolated guest running: Force Stop through the same confirmation.
        try {
          await browser.tauri.switchWindow("main");
          if ((await (await libraryVmState()).getText()).startsWith("Running")) {
            if (!(await $('#context-menu button[data-action="force-stop"]').isExisting())) {
              await freshClick('button[data-action="vm-actions"]', { what: "Library Actions (cleanup)" });
            }
            await freshClick('#context-menu button[data-action="force-stop"]', { what: "cleanup Force Stop" });
            await freshClick('#force-stop-modal [data-modal="force-stop"]', { what: "cleanup confirm" });
            await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", { timeout: 120_000 });
          }
        } catch (error) {
          console.log(`[shutdown-stall] cleanup failed: ${String(error)}`);
        }
      }
    }
    fs.writeFileSync(path.join(artifacts, "shutdown-stall.json"),
      `${JSON.stringify({ verdict: "PASS", ...evidence }, null, 2)}\n`);
  });

  (phase === "console-performance" ? it : it.skip)("measures the native SDL3 Console transport CPU and presentation boundary", async () => {
    const library = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_LIBRARY!);
    const application = path.resolve(process.env.NS_SILICONSHEEP_UI_TEST_BINARY!);
    const artifacts = path.join(path.dirname(library), "artifacts");
    fs.mkdirSync(artifacts, { recursive: true });
    const manifest = readManifest(library);
    expect(manifest).toHaveLength(1);
    const vmId = manifest[0].id as string;
    const vmDir = path.join(library, vmId);
    const logsDir = path.join(vmDir, "logs");

    const newestActiveLog = (notBefore: number) => {
      if (!fs.existsSync(logsDir)) return "";
      const latest = fs.readdirSync(logsDir)
        .filter((name) => name.endsWith(".log"))
        .map((name) => ({ name, modified: fs.statSync(path.join(logsDir, name)).mtimeMs }))
        .filter((entry) => entry.modified >= notBefore - 1_000)
        .sort((left, right) => right.modified - left.modified)[0];
      return latest ? fs.readFileSync(path.join(logsDir, latest.name), "utf8") : "";
    };
    const waitForReady = async (notBefore: number) => browser.waitUntil(async () => (
      newestActiveLog(notBefore).includes("[READY] desktop settled")
    ), {
      timeout: 180_000,
      interval: 500,
      timeoutMsg: "Performance fixture did not reach the authentic settled Finder boundary",
    });
    const stopFromLibrary = async () => {
      await focusMacList();
      await shutDownFromLibrary();
      await browser.waitUntil(async () => (await (await libraryVmState()).getText()) === "Stopped", {
        timeout: 30_000,
        timeoutMsg: "Performance fixture did not stop cleanly",
      });
    };

    await focusMacList();
    const sdl3LaunchStartedAt = Date.now();
    await freshClick(`button[data-action="launch"][data-id="${vmId}"]`);
    await acceptStartupGraphics();
    await waitForSdl3RunningPanel(vmId);
    await waitForGuestPixels(vmId, 45_000);
    await waitForReady(sdl3LaunchStartedAt);
    await browser.pause(3_000);
    const sdl3EmulatorPid = managedEmulatorProcess(vmDir);
    const launchLog = newestActiveLog(sdl3LaunchStartedAt);
    if (!launchLog.includes("[WINDOW] created #1") || !launchLog.includes("requested_visible=1")) {
      throw new Error("SheepStation launch did not create the visible SDL3 Console window");
    }

    const sdl3Warmup = await measureCpuWindow("sdl3-visible-warmup", 12_000, sdl3EmulatorPid, application);
    const windows = [];
    const presentFrameCounts: Array<{ label: string; before: number; after: number; delta: number; cpuPct: number | null }> = [];
    for (let round = 0; round < 2; round += 1) {
      const statsBeforeVisible = await readSdl3Stats(vmId);
      windows.push(await measureCpuWindow(`sdl3-visible-${round + 1}`, 12_000, sdl3EmulatorPid, application));
      const statsAfterVisible = await readSdl3Stats(vmId);
      presentFrameCounts.push({
        label: `sdl3-visible-${round + 1}`,
        before: statsBeforeVisible.presentFrames ?? 0,
        after: statsAfterVisible.presentFrames ?? 0,
        delta: (statsAfterVisible.presentFrames ?? 0) - (statsBeforeVisible.presentFrames ?? 0),
        cpuPct: statsAfterVisible.cpuPct,
      });

      await setVmWindowVisibility(vmId, false);
      await browser.waitUntil(async () => newestActiveLog(sdl3LaunchStartedAt).includes("[VIDEO] native fallback window hidden"), {
        timeout: 10_000,
        interval: 100,
        timeoutMsg: "SDL3 Console window did not hide",
      });
      await browser.pause(2_000);
      windows.push(await measureCpuWindow(`sdl3-hidden-${round + 1}`, 12_000, sdl3EmulatorPid, application));
      if (round === 0) {
        await setVmWindowVisibility(vmId, true);
        await browser.waitUntil(async () => newestActiveLog(sdl3LaunchStartedAt).includes("[VIDEO] native fallback window shown"), {
          timeout: 10_000,
          interval: 100,
          timeoutMsg: "SDL3 Console window did not show",
        });
      }
    }
    await setVmWindowVisibility(vmId, true);
    await browser.waitUntil(async () => (
      newestActiveLog(sdl3LaunchStartedAt).includes("[VIDEO] native fallback window shown")
    ), {
      timeout: 10_000,
      interval: 100,
      timeoutMsg: "Native Window recovery did not complete on the emulator main thread",
    });
    await stopFromLibrary();

    const visibleSamples = windows.filter((sample) => sample.label.startsWith("sdl3-visible-"));
    const hiddenSamples = windows.filter((sample) => sample.label.startsWith("sdl3-hidden-"));
    const pairedVisibleMinusHiddenEmulator = visibleSamples.map((sample, index) => Number((
      sample.emulatorCpuPercent - hiddenSamples[index].emulatorCpuPercent
    ).toFixed(2)));
    const pairedVisibleMinusHiddenHost = visibleSamples.map((sample, index) => Number((
      sample.applicationHostCpuPercent - hiddenSamples[index].applicationHostCpuPercent
    ).toFixed(2)));
    const visibleEmulatorMedian = median(visibleSamples.map((sample) => sample.emulatorCpuPercent));
    const hiddenEmulatorMedian = median(hiddenSamples.map((sample) => sample.emulatorCpuPercent));
    const summary = {
      timingQualified: false,
      timingQualificationReason: "no whole-host exclusive lease; diagnostic samples only",
      boundary: "stable Finder; process CPU time divided by wall time over alternating 12-second windows",
      workload: "idle Mac OS 9.2.2 Finder under the native SDL3 Console",
      nativeWindow: "created visible; Library Hide/Show actions toggled SDL3 native window cleanly",
      warmupsExcludedFromMedians: [sdl3Warmup],
      samples: windows,
      presentFrameCounts,
      medians: {
        visibleEmulatorCpuPercent: visibleEmulatorMedian,
        hiddenEmulatorCpuPercent: hiddenEmulatorMedian,
        visibleApplicationHostCpuPercent: median(visibleSamples.map((sample) => sample.applicationHostCpuPercent)),
        hiddenApplicationHostCpuPercent: median(hiddenSamples.map((sample) => sample.applicationHostCpuPercent)),
      },
      deltas: {
        pairedVisibleMinusHiddenEmulatorCpuPercentagePoints: pairedVisibleMinusHiddenEmulator,
        medianVisibleMinusHiddenEmulatorCpuPercentagePoints: median(pairedVisibleMinusHiddenEmulator),
        pairedVisibleMinusHiddenHostCpuPercentagePoints: pairedVisibleMinusHiddenHost,
        medianVisibleMinusHiddenHostCpuPercentagePoints: median(pairedVisibleMinusHiddenHost),
      },
      interpretation: "UNQUALIFIED diagnostic: visible-minus-hidden measures the SDL3 render/present cost on top of idle guest execution.",
    };
    fs.writeFileSync(path.join(artifacts, "console-performance.json"), `${JSON.stringify(summary, null, 2)}\n`);
  });
});
