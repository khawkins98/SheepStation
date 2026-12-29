import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { checkUnclassicDisks, readExactManagedLog, unclassicRuntimeDir } from "./managed-run.ts";

test("lease parser binds exact role/run and refuses foreign or incomplete fixtures", () => {
  // Synthetic host-file parser controls; none is evidence of a guest boot.
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "managed-run-fixture-"));
  try {
    const vm = path.join(root, "[owned].sheepvm"), slot = path.join(root, "slot0");
    const run = path.join(slot, "runs", "run-with-hyphens");
    fs.mkdirSync(vm, { recursive: true });fs.mkdirSync(run, { recursive: true });
    fs.writeFileSync(path.join(run, "boot.log"), "owned");
    fs.symlinkSync(path.join(run, "boot.log"), path.join(vm, "last_run.log"));
    const value = { label: "siliconsheep", wrapper_pid: "123", emu_pid: "456", start: "789",
      rundir: run, binary: process.execPath, env: `HOME=${vm}` };
    const write = (v: Record<string, string>, file = path.join(slot, "lease")) =>
      fs.writeFileSync(file, Object.entries(v).map(([k, x]) => `${k}=${x}`).join("\n") + "\n");
    write(value);assert.equal(readExactManagedLog(vm, process.execPath).text, "owned");
    // A newer-looking unrelated log is never considered.
    fs.writeFileSync(path.join(run, "foreign-newer.log"), "foreign");
    assert.equal(readExactManagedLog(vm).text, "owned");
    for (const extra of [{ emu_pid: "" }, { start: "0" }, { label: "other" },
      { env: `HOME=${vm}-foreign` }, { rundir: vm }]) {
      write({ ...value, ...extra });assert.throws(() => readExactManagedLog(vm), /FATAL-HARNESS/);
    }
    const live = [{ pid: 123, ppid: 1 }, { pid: 456, ppid: 123 }];
    const active = { ...value, dry_run: "0" };
    write(active);
    assert.equal(readExactManagedLog(vm, process.execPath, live).identity.emulatorPid, 456);
    assert.throws(() => readExactManagedLog(vm, process.execPath, [live[0], { pid: 456, ppid: 99 }]), /FATAL-HARNESS/);
    for (const extra of [{ dry_run: "1" }, { end: "123" }, { exit_status: "0" }]) {
      write({ ...active, ...extra });
      assert.throws(() => readExactManagedLog(vm, process.execPath, live), /FATAL-HARNESS/);
    }
    write(active, path.join(run, "lease.snapshot"));
    write({ ...value, rundir: vm });
    assert.throws(() => readExactManagedLog(vm, process.execPath, live), /FATAL-HARNESS/);
    assert.equal(readExactManagedLog(vm).identity.run, fs.realpathSync(run));
    assert.throws(() => readExactManagedLog(vm, "/bin/echo"), /FATAL-HARNESS/);
  } finally { fs.rmSync(root, { recursive: true, force: true }); }
});

test("direct-Rust logs/<ts>.log parser binds launch-receipt, live process, and post-exit ROM receipt", () => {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "managed-run-direct-"));
  try {
    const vm = path.join(root, "[owned].sheepvm");
    const foreignVm = path.join(root, "[owned].sheepvm-foreign");
    const logsDir = path.join(vm, "logs");
    fs.mkdirSync(logsDir, { recursive: true });
    fs.mkdirSync(foreignVm, { recursive: true });
    const log = path.join(logsDir, "1700000000.log");
    fs.writeFileSync(log, "direct-owned");
    fs.symlinkSync(log, path.join(vm, "last_run.log"));

    // Missing any receipt or live process refuses.
    assert.throws(() => readExactManagedLog(vm, process.execPath), /FATAL-HARNESS/);

    const receiptPath = path.join(vm, "launch-receipt.json");
    const baseReceipt = {
      schema: 1,
      vmId: "[owned].sheepvm",
      macName: "Test Mac",
      profile: "newworld-native-product-v0228",
      launcherPid: 123,
      launcherUid: 501,
      launcherBirth: 1700000000000,
      emulatorPid: 456,
      emulatorPath: process.execPath,
      startedUnixMs: 1700000000000,
    };
    fs.writeFileSync(receiptPath, JSON.stringify(baseReceipt));

    const live = [
      { pid: 123, ppid: 1, command: "/Applications/SheepStation" },
      { pid: 456, ppid: 123, command: `/path/SheepShaver --config ${path.join(vm, "prefs")} --nvram-id abc` },
    ];
    const direct = readExactManagedLog(vm, process.execPath, live);
    assert.equal(direct.text, "direct-owned");
    assert.equal(direct.identity.log, fs.realpathSync(log));
    assert.equal(direct.identity.run, fs.realpathSync(logsDir));
    assert.equal(direct.identity.home, fs.realpathSync(vm));
    assert.equal(direct.identity.binary, fs.realpathSync(process.execPath));
    assert.equal(direct.identity.emulatorPid, 456);
    assert.equal(direct.identity.start, 1700000000);

    // Foreign binary, wrong ppid, or foreign --config prefix refuses.
    assert.throws(() => readExactManagedLog(vm, "/bin/echo", live), /FATAL-HARNESS/);
    assert.throws(() => readExactManagedLog(vm, process.execPath, [live[0], { ...live[1], ppid: 99 }]), /FATAL-HARNESS/);
    assert.throws(() => readExactManagedLog(vm, process.execPath, [
      live[0],
      { pid: 456, ppid: 123, command: `/path/SheepShaver --config ${path.join(foreignVm, "prefs")}` },
    ]), /FATAL-HARNESS/);

    // Incomplete or foreign vmId receipt refuses.
    fs.writeFileSync(receiptPath, JSON.stringify({ ...baseReceipt, vmId: "other.sheepvm" }));
    assert.throws(() => readExactManagedLog(vm, process.execPath, live), /FATAL-HARNESS/);

    // Without launch-receipt.json, live process table with matching SheepShaver --config resolves cleanly.
    fs.unlinkSync(receiptPath);
    const liveWithExecPath = [
      { pid: 123, ppid: 1, command: "/Applications/SheepStation" },
      { pid: 456, ppid: 123, command: `/path/SheepShaver --config ${path.join(vm, "prefs")}` },
    ];
    assert.equal(readExactManagedLog(vm, undefined, liveWithExecPath).identity.emulatorPid, 456);
    assert.throws(() => readExactManagedLog(vm, undefined, [
      live[0],
      { pid: 456, ppid: 123, command: `/path/SheepShaver --config ${path.join(foreignVm, "prefs")}` },
    ]), /FATAL-HARNESS/);

    // Post-exit read with rom-source.json resolves without live receipt.
    fs.writeFileSync(path.join(vm, "rom-source.json"), JSON.stringify({
      launcher_pid: 456,
      launched_at_ms: 1700000000000,
    }));
    const postExit = readExactManagedLog(vm, process.execPath);
    assert.equal(postExit.identity.emulatorPid, 456);
    assert.equal(postExit.identity.start, 1700000000);
    assert.equal(postExit.identity.binary, fs.realpathSync(process.execPath));
  } finally { fs.rmSync(root, { recursive: true, force: true }); }
});

test("UnClassic requires both exact writable ATA backends in the current log", () => {
  const system = "/Mac OS 9 (installed).dsk";
  const apps = "/UnClassic.dsk";
  const main = `[ATA] backend: ${system} (8388608 sectors, read-write)`;
  const slave = `[ATA] slave backend: ${apps} (65680 sectors, read-write)`;
  const log = [main, slave].join("\n");
  checkUnclassicDisks(log, system, apps);
  for (const bad of [main, slave, log.replace(system, system + ".old"),
    log.replace(apps, apps + ".old"), log.replace("read-write", "read-only"),
    log + "\n" + slave, log + "\n" + main]) {
    assert.throws(() => checkUnclassicDisks(bad, system, apps), /ATA/);
  }
});

test("UnClassic uses the canonical VM and counts socket path bytes", () => {
  const root = fs.mkdtempSync("/tmp/uc-");
  try {
    const home = fs.realpathSync(root);
    assert.equal(unclassicRuntimeDir(root), path.join(home, "unclassic"));
    const long = path.join(home, "é".repeat(48));
    fs.mkdirSync(long);
    const alias = path.join(home, "alias");
    fs.symlinkSync(long, alias);
    assert.match(path.basename(unclassicRuntimeDir(alias)), /^uc-vm-\d+-[a-f0-9]{16}$/);
    assert.equal(unclassicRuntimeDir(long), unclassicRuntimeDir(alias));
  } finally {
    fs.rmSync(root, { recursive: true, force: true });
  }
});
