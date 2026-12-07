import { describe, expect, it } from "vitest";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { recordConsoleHarnessRefusal } from "./console-harness-refusal";

describe("Console observer evidence cannot excuse terminal failures", () => {
  it("retains phase and existing exact run identity without writing a runner verdict", () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "console-refusal-test-"));
    try {
      const unusedTarget = path.join(dir, "unused-runner.json");
      fs.writeFileSync(path.join(dir, "console-exact-run-identity.json"), JSON.stringify({ emulatorPid: 123, start: "exact-start" }));
      const started = Date.now();
      expect(recordConsoleHarnessRefusal("console-geometry", "uncertain snapshot", dir, {
        NS_SILICONSHEEP_UI_TEST_PHASE: "ati-resize", NS_CONSOLE_REFUSAL_FILE: unusedTarget,
      })).toMatch(/^FATAL-HARNESS: Console observation unmeasured/);
      const record = JSON.parse(fs.readFileSync(path.join(dir, "console-harness-refusal.json"), "utf8"));
      expect(record).toMatchObject({ schema: 1, state: "console-observer-refusal", observation: "UNMEASURED",
        phase: "ati-resize", reason: "console-geometry", runIdentity: { emulatorPid: 123, start: "exact-start" } });
      expect(record.writtenAt).toBeGreaterThanOrEqual(started);
      expect(record.verdict).toBeUndefined();
      expect(record.terminalOutcome).toBe("not classified by this artifact");
      expect(fs.existsSync(unusedTarget)).toBe(false);
      fs.unlinkSync(path.join(dir, "console-exact-run-identity.json"));
      recordConsoleHarnessRefusal("console-activity-theme", "theme changed", dir, {});
      expect(JSON.parse(fs.readFileSync(path.join(dir, "console-harness-refusal.json"), "utf8")).runIdentity).toBe(null);
    } finally { fs.rmSync(dir, { recursive: true, force: true }); }
  });
  it.each([undefined, null, {}, [], "", " ", "x".repeat(8193)])("rejects malformed detail %#", (detail) => {
    expect(() => recordConsoleHarnessRefusal("console-geometry", detail as string, "/unused")).toThrow("Invalid Console refusal detail");
  });
});
