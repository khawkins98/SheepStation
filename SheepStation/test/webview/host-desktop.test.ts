import { describe, expect, it } from "vitest";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { hiddenConsoleMessage, hostDesktopLock, recordHostRefusal } from "./host-desktop.ts";

const answer = (stdout: string, status: number | null = 0, error?: Error) =>
  () => ({ status, stdout, stderr: "", error });

describe("host desktop lock lookup (#2501)", () => {
  it("asks the shared sheeplib probe from the tools directory", () => {
    const calls: Array<{ command: string; args: string[]; cwd: string }> = [];
    const lock = hostDesktopLock({ NS_SHEEP_TOOLS_DIR: "/repo/SheepShaver/tools" }, (command, args, options) => {
      calls.push({ command, args, cwd: options.cwd });
      return { status: 0, stdout: '{"state": "locked", "detail": "current-user console is locked"}\n', stderr: "" };
    });
    expect(lock).toEqual({ state: "locked", detail: "current-user console is locked" });
    expect(calls).toEqual([{ command: "python3", args: ["-m", "sheeplib.golden_path", "desktop-lock"],
                             cwd: "/repo/SheepShaver/tools" }]);
  });

  it("never turns a failed or malformed probe into unlocked", () => {
    for (const run of [answer("", 1), answer("", null, new Error("spawn python3 ENOENT")),
                       answer("not json"), answer('{"state": "yes"}'), answer("{}")]) {
      expect(hostDesktopLock({}, run).state).toBe("unknown");
    }
  });

  it("names the lock state in the hidden-Console error", () => {
    const locked = hiddenConsoleMessage({ state: "locked", detail: "current-user console is locked" });
    expect(locked).toContain("Console is hidden: frame-pacing observation clock is unavailable");
    expect(locked).toContain("LOCKED");
    expect(hiddenConsoleMessage({ state: "unknown", detail: "flag not published" }))
      .toContain("lock state UNKNOWN");
    expect(hiddenConsoleMessage({ state: "unlocked", detail: "flag false" }))
      .toContain("failed to become visible");
  });

  it("hands only a measured lock to the driver, and only when the driver asked", () => {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "host-refusal-"));
    const file = path.join(dir, "refusal.json");
    const env = { NS_GOLDEN_HOST_REFUSAL_FILE: file, NS_GOLDEN_HOST_REFUSAL_NONCE: "n1" };
    expect(recordHostRefusal({ state: "unknown", detail: "x" }, "before-pacing", env)).toBe(false);
    expect(recordHostRefusal({ state: "unlocked", detail: "x" }, "before-pacing", env)).toBe(false);
    expect(fs.existsSync(file)).toBe(false);
    expect(recordHostRefusal({ state: "locked", detail: "x" }, "before-pacing", {})).toBe(false);
    expect(recordHostRefusal({ state: "locked", detail: "x" }, "before-pacing", env)).toBe(true);
    expect(JSON.parse(fs.readFileSync(file, "utf8")))
      .toEqual({ nonce: "n1", state: "locked", detail: "x", boundary: "before-pacing" });
    fs.rmSync(dir, { recursive: true, force: true });
  });
});
