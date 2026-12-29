import { createHash } from "node:crypto";
import fs from "node:fs";
import path from "node:path";

// Direct launches publish the actual ATA backends in the owned boot log.
// A slot's "launch" file is absent on this route.
export function checkUnclassicDisks(log: string, system: string, apps: string): void {
  for (const [label, disk] of [["backend", system], ["slave backend", apps]]) {
    const prefix = `[ATA] ${label}: `;
    const records = log.split("\n").filter(line => line.startsWith(prefix));
    if (records.length !== 1 || !records[0].startsWith(prefix + disk + " (")
        || !/^ \(\d+ sectors, read-write\)$/.test(records[0].slice(prefix.length + disk.length))) {
      throw new Error(`Unexpected UnClassic ATA ${label}`);
    }
  }
}

// Match unclassic_mac::runtime_dir, including the macOS sockaddr_un byte limit.
export function unclassicRuntimeDir(vmDir: string): string {
  const home = fs.realpathSync(vmDir);
  const direct = path.join(home, "unclassic");
  if (Buffer.byteLength(path.join(direct, "uc3")) <= 103) return direct;
  const digest = createHash("sha256").update(home).digest("hex").slice(0, 16);
  return path.join(fs.realpathSync("/tmp"), `uc-vm-${process.geteuid!()}-${digest}`);
}

interface LiveProcess {
  pid: number;
  ppid: number;
  command?: string;
}

function matchesDirectSheepShaverConfig(command: string | undefined, prefsCandidates: string[]): string | null {
  if (!command) return null;
  const configIdx = command.indexOf(" --config ");
  if (configIdx <= 0) return null;
  const before = command.slice(0, configIdx);
  const firstToken = before.split(/\s+/)[0];
  const isSheepShaver = path.basename(before) === "SheepShaver"
    || path.basename(firstToken) === "SheepShaver";
  if (!isSheepShaver) return null;
  const after = command.slice(configIdx + " --config ".length);
  const ownsPrefs = prefsCandidates.some((prefsPath) =>
    after.startsWith(prefsPath)
    && (after.length === prefsPath.length || /\s/.test(after[prefsPath.length])));
  return ownsPrefs ? before : null;
}

function readDirectManagedLog(
  vmDir: string,
  home: string,
  log: string,
  run: string,
  expectedBinary?: string,
  live?: ReadonlyArray<LiveProcess>,
) {
  if (fs.lstatSync(run).isSymbolicLink()) {
    throw new Error("FATAL-HARNESS: direct launch logs directory must not be a symlink");
  }
  const logStat = fs.lstatSync(log);
  if (logStat.isSymbolicLink() || !logStat.isFile() || path.extname(log) !== ".log") {
    throw new Error("FATAL-HARNESS: direct launch log must be a regular .log file inside logs/");
  }

  const resolvedVmDir = path.resolve(vmDir);
  const prefsCandidates = [...new Set([
    path.join(home, "prefs"),
    path.join(resolvedVmDir, "prefs"),
  ])];
  const receiptPath = path.join(home, "launch-receipt.json");
  const romSourcePath = path.join(home, "rom-source.json");

  let wrapperPid = 0;
  let emulatorPid = 0;
  let start = 0;
  let binary = "";
  let hasAuthority = false;

  if (fs.existsSync(receiptPath) && !fs.lstatSync(receiptPath).isSymbolicLink()) {
    let raw: Record<string, unknown>;
    try {
      raw = JSON.parse(fs.readFileSync(receiptPath, "utf8")) as Record<string, unknown>;
    } catch {
      throw new Error("FATAL-HARNESS: unreadable direct launch receipt");
    }
    if (raw.schema !== 1
        || typeof raw.vmId !== "string" || raw.vmId !== path.basename(home)
        || typeof raw.launcherPid !== "number" || !Number.isInteger(raw.launcherPid) || raw.launcherPid <= 0
        || typeof raw.emulatorPid !== "number" || !Number.isInteger(raw.emulatorPid) || raw.emulatorPid <= 0
        || typeof raw.emulatorPath !== "string" || !raw.emulatorPath
        || typeof raw.startedUnixMs !== "number" || !Number.isFinite(raw.startedUnixMs) || raw.startedUnixMs <= 0) {
      throw new Error("FATAL-HARNESS: incomplete direct launch receipt identity");
    }
    wrapperPid = raw.launcherPid;
    emulatorPid = raw.emulatorPid;
    start = Math.floor(raw.startedUnixMs / 1000);
    binary = fs.realpathSync(raw.emulatorPath);
    hasAuthority = true;
  } else if (live) {
    const matches = live.flatMap((proc) => {
      const exe = matchesDirectSheepShaverConfig(proc.command, prefsCandidates);
      return exe ? [{ proc, exe }] : [];
    });
    if (matches.length !== 1) {
      throw new Error("FATAL-HARNESS: no unique live emulator process for direct launch");
    }
    const { proc, exe } = matches[0];
    emulatorPid = proc.pid;
    wrapperPid = proc.ppid;
    binary = fs.existsSync(exe) ? fs.realpathSync(exe) : exe;
    const stemMatch = path.basename(log, ".log").match(/^(\d+)/);
    start = stemMatch ? Number(stemMatch[1]) : Math.floor(logStat.mtimeMs / 1000);
    hasAuthority = true;
  }

  if (!hasAuthority && fs.existsSync(romSourcePath) && !fs.lstatSync(romSourcePath).isSymbolicLink()) {
    let raw: Record<string, unknown>;
    try {
      raw = JSON.parse(fs.readFileSync(romSourcePath, "utf8")) as Record<string, unknown>;
    } catch {
      throw new Error("FATAL-HARNESS: unreadable ROM launch receipt");
    }
    if (typeof raw.launcher_pid !== "number" || !Number.isInteger(raw.launcher_pid) || raw.launcher_pid <= 0
        || typeof raw.launched_at_ms !== "number" || !Number.isFinite(raw.launched_at_ms) || raw.launched_at_ms <= 0) {
      throw new Error("FATAL-HARNESS: incomplete ROM launch receipt identity");
    }
    emulatorPid = raw.launcher_pid;
    wrapperPid = raw.launcher_pid;
    start = Math.floor(raw.launched_at_ms / 1000);
    binary = expectedBinary ? fs.realpathSync(expectedBinary) : "";
    hasAuthority = true;
  }

  if (!hasAuthority) {
    throw new Error("FATAL-HARNESS: direct launch log lacks launch authority");
  }
  if (expectedBinary && (!binary || binary !== fs.realpathSync(expectedBinary))) {
    throw new Error("FATAL-HARNESS: foreign executable in direct launch");
  }

  if (live) {
    const liveEmu = live.find((p) => p.pid === emulatorPid && p.ppid === wrapperPid);
    const liveWrapper = live.some((p) => p.pid === wrapperPid);
    if (!liveWrapper || !liveEmu) {
      throw new Error("FATAL-HARNESS: no live emulator child for this direct launch");
    }
    if (liveEmu.command !== undefined && !matchesDirectSheepShaverConfig(liveEmu.command, prefsCandidates)) {
      throw new Error("FATAL-HARNESS: live emulator process does not own this VM config");
    }
  }

  const identity = { log, run, home, binary, wrapperPid, emulatorPid, start };
  return { identity, text: fs.readFileSync(log, "utf8") };
}

export function readExactManagedLog(vmDir: string, expectedBinary?: string,
  live?: ReadonlyArray<LiveProcess>) {
  const home = fs.realpathSync(vmDir);
  const log = fs.realpathSync(path.join(vmDir, "last_run.log"));
  const run = path.dirname(log);
  if (path.basename(run) === "logs" && path.dirname(run) === home) {
    return readDirectManagedLog(vmDir, home, log, run, expectedBinary, live);
  }
  const slot = path.dirname(path.dirname(run));
  const fields = (file: string): Record<string, string> => Object.fromEntries(
    fs.readFileSync(file, "utf8").split("\n").filter((line) => line.includes("="))
      .map((line) => [line.slice(0, line.indexOf("=")), line.slice(line.indexOf("=") + 1)]));
  // The run snapshot survives slot reuse. The live lease is allowed only when
  // it names this exact run; never discover a run from log text or mtime.
  const current = path.join(slot, "lease");
  const lease = (live ? [current] : [path.join(run, "lease.snapshot"), current])
    .filter((file) => fs.existsSync(file)).map((file) => ({ file, value: fields(file) }))
    .find(({ value }) => value.rundir && fs.existsSync(value.rundir)
      && fs.realpathSync(value.rundir) === run);
  if (!lease) throw new Error("FATAL-HARNESS: log lacks its exact slot lease");
  const v = lease.value;
  if ([v.wrapper_pid, v.emu_pid, v.start].some((n) => !/^[1-9][0-9]*$/.test(n ?? ""))
      || v.label !== "siliconsheep" || !v.binary) {
    throw new Error("FATAL-HARNESS: incomplete PID/start/run identity");
  }
  const homes = new Set([home, path.resolve(vmDir)]);
  const ownsHome = [...homes].some((candidate) => {
    const marker = `HOME=${candidate}`;
    const index = (v.env ?? "").indexOf(marker);
    return index >= 0 && (index === 0 || /\s/.test(v.env[index - 1]))
      && (index + marker.length === v.env.length || /\s/.test(v.env[index + marker.length]));
  });
  const binary = fs.realpathSync(v.binary);
  if (!ownsHome || (expectedBinary && binary !== fs.realpathSync(expectedBinary))) {
    throw new Error("FATAL-HARNESS: foreign profile or executable lease");
  }
  const identity = { log, run, home, binary, wrapperPid: Number(v.wrapper_pid),
    emulatorPid: Number(v.emu_pid), start: Number(v.start) };
  // Reading historical logs is safe after exit. Activating a host menu must
  // match the current wrapper and its direct child, even if a PID was reused.
  if (live && (v.dry_run !== "0" || "exit_status" in v || "end" in v ||
      !live.some(p => p.pid === identity.wrapperPid) ||
      !live.some(p => p.pid === identity.emulatorPid && p.ppid === identity.wrapperPid))) {
    throw new Error("FATAL-HARNESS: no live emulator child for this lease");
  }
  return { identity, text: fs.readFileSync(log, "utf8") };
}
