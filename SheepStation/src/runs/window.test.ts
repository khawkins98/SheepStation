import { describe, expect, it } from "vitest";

import { af0Tone, formatAge, renderRunsBoard, type RunsBoard } from "./window.ts";

function board(over: Partial<RunsBoard> = {}): RunsBoard {
  return { schema: "sheep-runs/1", generated_at: 0, ended_window_s: 900, running: [], ended: [], ...over };
}

describe("Runs window (#2207)", () => {
  it("formats ages like the terminal board", () => {
    expect(formatAge(45)).toBe("45s");
    expect(formatAge(125)).toBe("2m05s");
    expect(formatAge(3720)).toBe("1h02m");
    expect(formatAge(null)).toBe("?");
  });

  it("colours $AF0 by severity but keeps the wording verbatim", () => {
    expect(af0Tone("BOMB 0002 dsAddressErr at t+536s; now 000a")).toBe("bomb");
    expect(af0Tone("no error sampled yet; now ffff, last change t+0s; NO SAMPLE for 200s: sampling stopped, value is stale")).toBe("warn");
    expect(af0Tone("unmeasured (exit block cut off; its error records may be missing)")).toBe("warn");
    expect(af0Tone("no error sampled yet; now 0000")).toBe("plain");
  });

  it("renders a running row with title, OVER, $AF0 and launcher, escaped", () => {
    const html = renderRunsBoard(board({
      running: [{
        kind: "slot", where: "slot0", emu_pid: 42, title: "slot 0 · #2043 · <b>x</b>",
        elapsed_s: 700, timeout_s: 600, launcher: "a shell", launcher_cwd: "/wt/2043",
        boot_log: "/tmp/ss-slots/slot0/runs/r/boot.log", last_line: "[JIT] warm",
        af0: "BOMB 0002 dsAddressErr at t+536s; now 000a (live)",
      }],
    }));
    expect(html).toContain("slot 0 · #2043 · &lt;b&gt;x&lt;/b&gt;");
    expect(html).not.toContain("<b>x</b>");
    expect(html).toContain("OVER");
    expect(html).toContain("runs-af0--bomb");
    expect(html).toContain("/wt/2043");
    expect(html).toContain("[JIT] warm");
  });

  it("says plainly when nothing is running, and labels ended $AF0 as not a screen verdict", () => {
    const html = renderRunsBoard(board({
      ended: [{ where: "slot1", ended_ago_s: 65, title: "slot 1 · #? · x", outcome: "timed out · boot verdict NONE (no --expect)", af0: "unmeasured (NS_UI_AUTH=1 not in the launch record)" }],
    }));
    expect(html).toContain("No emulators are running on this host.");
    expect(html).toContain("1m05s ago");
    expect(html).toContain("not a screen verdict");
    expect(html).toContain("Ended in the last 15 min");
  });

  it("a null field costs that field, not the board, and a zero timeout is no timeout", () => {
    const html = renderRunsBoard(board({
      running: [{ kind: "slot", where: "slot2", emu_pid: 3, title: null as unknown as string,
        elapsed_s: 30, timeout_s: 0, launcher: "", launcher_cwd: "", boot_log: null, last_line: "", af0: "" }],
    }));
    expect(html).toContain("slot2");
    expect(html).not.toContain("OVER");
    expect(html).not.toContain(" of ");
  });

  it("an unleased (e2e) row says why it has no log line", () => {
    const html = renderRunsBoard(board({
      running: [{ kind: "unleased", where: "pid 9", emu_pid: 9, title: "e2e · #? · main · run_smoke",
        elapsed_s: 30, timeout_s: null, launcher: "", launcher_cwd: "", boot_log: null, last_line: "", af0: "" }],
    }));
    expect(html).toContain("not a slot run");
  });

  it("renders a sheepstation native-launch row with running/ended sheep-runs/1 board", () => {
    const html = renderRunsBoard(board({
      generated_at: 1700000000,
      ended_window_s: 900,
      running: [{
        kind: "sheepstation", where: "LiveMac.sheepvm", emu_pid: 99, title: "Live Mac",
        elapsed_s: 12, timeout_s: null, launcher: "SheepStation", launcher_cwd: "",
        boot_log: "/tmp/LiveMac.sheepvm/last_run.log", last_line: "[READY] desktop settled", af0: "",
      }],
      ended: [],
    }));
    expect(html).toContain("LiveMac.sheepvm");
    expect(html).toContain("Live Mac");
    expect(html).toContain("[READY] desktop settled");
    expect(html).toContain("Running <span class=\"runs-count\">1</span>");
  });
});
