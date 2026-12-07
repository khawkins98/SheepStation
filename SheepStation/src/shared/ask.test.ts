import { beforeAll, describe, expect, it, vi } from "vitest";
import { askTextOutcome, enterConfirms, renderConfirmActions } from "./ask.ts";

beforeAll(() => {
  // The shared escaper delegates to a text node; same stub the other suites use.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;").replaceAll('"', "&quot;");
        },
      };
    },
  });
});

describe("the actions row", () => {
  it("names the action rather than saying OK", () => {
    // The native dialogs this replaces could only say OK/Cancel. A button that names what it
    // does is most of what makes a dialog answerable without reading the body twice.
    const html = renderConfirmActions({ confirmLabel: "Delete Permanently" });
    expect(html).toContain(">Delete Permanently<");
    expect(html).toContain('data-modal="confirm"');
    expect(html).toContain('data-modal="cancel"');
  });

  it("puts cancel before confirm", () => {
    const html = renderConfirmActions({ confirmLabel: "Do It" });
    expect(html.indexOf('data-modal="cancel"')).toBeLessThan(html.indexOf('data-modal="confirm"'));
  });

  it("styles an irreversible action as destructive", () => {
    expect(renderConfirmActions({ confirmLabel: "Delete", destructive: true }))
      .toContain("btn-danger-hover");
    expect(renderConfirmActions({ confirmLabel: "Save" })).not.toContain("btn-danger-hover");
  });

  it("lets the cancel button be renamed", () => {
    expect(renderConfirmActions({ confirmLabel: "Go", cancelLabel: "Not Now" }))
      .toContain(">Not Now<");
  });

  it("escapes labels", () => {
    const html = renderConfirmActions({ confirmLabel: '<script>"x"' });
    expect(html).not.toContain("<script>");
    expect(html).toContain("&lt;script&gt;");
  });
});

describe("what Enter does", () => {
  it("presses the confirm button for a reversible action", () => {
    expect(enterConfirms(false)).toBe(true);
    expect(enterConfirms(undefined)).toBe(true);
  });

  it("never presses an irreversible one", () => {
    // The rule the Remove This Disk dialog already follows. A stray Return arriving while a
    // destructive dialog happens to be up must not be able to carry it out.
    expect(enterConfirms(true)).toBe(false);
  });
});

describe("a submitted text value", () => {
  it("is trimmed", () => {
    expect(askTextOutcome("  Blue Disk  ")).toEqual({ ok: true, value: "Blue Disk" });
  });

  it("refuses empty rather than handing back a blank", () => {
    // prompt() returned "" for a cleared field and null for cancel, and callers rarely told
    // them apart. Rejecting empty in the dialog means the resolved value is always usable.
    expect(askTextOutcome("   ")).toEqual({ ok: false, error: "Type something first." });
  });

  it("reports a validator's own words", () => {
    const outcome = askTextOutcome("0", (v) => v === "0" ? "Enter a size of at least 1 GB." : null);
    expect(outcome).toEqual({ ok: false, error: "Enter a size of at least 1 GB." });
  });

  it("validates the trimmed value, not the raw one", () => {
    const seen: string[] = [];
    askTextOutcome("  ok  ", (v) => { seen.push(v); return null; });
    expect(seen).toEqual(["ok"]);
  });

  it("accepts when the validator is satisfied", () => {
    expect(askTextOutcome("Work", () => null)).toEqual({ ok: true, value: "Work" });
  });
});
