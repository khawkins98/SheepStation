import { test } from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { readExactManagedLog } from "./managed-run.ts";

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
