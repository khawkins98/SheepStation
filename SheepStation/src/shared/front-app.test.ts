import { describe, expect, it } from "vitest";
import {
  FRONT_APP_PLACEHOLDER,
  applyTextIfChanged,
  extractSnapshotFrontApp,
  formatConsoleWindowTitle,
  formatFrontAppDisplay,
  parseUiSnapshotFrontApp,
  settledFrontApp,
} from "./front-app.ts";

describe("frontApp snapshot parsing and advisory formatting", () => {
  it("parses valid frontApp names including UTF-8 from MacRoman decoding", () => {
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"frontApp":"Finder"}')).toBe("Finder");
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"frontApp":"ClarisWorks™"}')).toBe("ClarisWorks™");
  });

  it("falls back to null on null, missing, empty, control-byte, or malformed payloads", () => {
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"frontApp":null}')).toBeNull();
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"windows":[{"title":"Desktop"}]}')).toBeNull();
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"frontApp":""}')).toBeNull();
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"frontApp":"   "}')).toBeNull();
    expect(parseUiSnapshotFrontApp('{"schemaVersion":1,"frontApp":"Find\\u0001er"}')).toBeNull();
    expect(parseUiSnapshotFrontApp("not-json")).toBeNull();
    expect(parseUiSnapshotFrontApp("")).toBeNull();
    expect(extractSnapshotFrontApp(null)).toBeNull();
    expect(extractSnapshotFrontApp(42)).toBeNull();
  });

  it("formats display placeholder and Console window title only when running with a known app", () => {
    expect(formatFrontAppDisplay("SimpleText")).toBe("SimpleText");
    expect(formatFrontAppDisplay(null)).toBe(FRONT_APP_PLACEHOLDER);
    expect(formatFrontAppDisplay(undefined)).toBe(FRONT_APP_PLACEHOLDER);
    expect(formatFrontAppDisplay("")).toBe(FRONT_APP_PLACEHOLDER);

    expect(formatConsoleWindowTitle("Mac OS 9.2.2 — My Mac", "Finder", true)).toBe(
      "Mac OS 9.2.2 — My Mac — Finder",
    );
    expect(formatConsoleWindowTitle("Mac OS 9.2.2 — My Mac", null, true)).toBe(
      "Mac OS 9.2.2 — My Mac",
    );
    expect(formatConsoleWindowTitle("Mac OS 9.2.2 — My Mac", "Finder", false)).toBe(
      "Mac OS 9.2.2 — My Mac",
    );
  });

  it("updates target textContent only when the displayed string changes", () => {
    let writes = 0;
    let current: string | null = "—";
    const el = {
      get textContent() {
        return current;
      },
      set textContent(value: string | null) {
        writes += 1;
        current = value;
      },
    };

    expect(applyTextIfChanged(el, "—")).toBe(false);
    expect(writes).toBe(0);

    expect(applyTextIfChanged(el, "Finder")).toBe(true);
    expect(writes).toBe(1);
    expect(current).toBe("Finder");

    expect(applyTextIfChanged(el, "Finder")).toBe(false);
    expect(writes).toBe(1);

    expect(applyTextIfChanged(el, "SimpleText")).toBe(true);
    expect(writes).toBe(2);
    expect(current).toBe("SimpleText");

    expect(applyTextIfChanged(null, "Finder")).toBe(false);
  });

  it("keeps the last real app while a background helper has its turn", () => {
    expect(settledFrontApp("Control Strip Extension", "Finder")).toBe("Finder");
    expect(settledFrontApp("Control Strip Extension", null)).toBeNull();
    expect(settledFrontApp("SimpleText", "Finder")).toBe("SimpleText");
    expect(settledFrontApp(null, "Finder")).toBeNull();
  });
});
