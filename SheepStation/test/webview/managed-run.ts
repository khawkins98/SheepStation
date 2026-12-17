import fs from "node:fs";
import path from "node:path";

export function readExactManagedLog(vmDir: string, expectedBinary?: string,
  live?: ReadonlyArray<{ pid: number; ppid: number }>) {
  const home = fs.realpathSync(vmDir);
  const log = fs.realpathSync(path.join(vmDir, "last_run.log"));
  const run = path.dirname(log);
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
