import { beforeAll, describe, expect, it, vi } from "vitest";
import { engineWarning, QUARANTINE_EXPLANATION, renderEngineWarningBanner, renderQuarantineBanner } from "./engine-warning.ts";

beforeAll(() => {
  // The shared escaper delegates to a text node; the same stub the settings suites use.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

const WARNING = "This SheepShaver is not a recognisable SheepStation build.";

describe("engine warning (#2529)", () => {
  it("says nothing for an identified NewSheep engine", () => {
    expect(engineWarning({ found: true, warning: null, source: "bundled" })).toBeNull();
    expect(renderEngineWarningBanner({ found: true, source: "discovered" })).toBe("");
  });

  it("says nothing when no engine was found: the first-run screen owns that case", () => {
    expect(renderEngineWarningBanner({ found: false, warning: WARNING })).toBe("");
    expect(renderEngineWarningBanner(null)).toBe("");
  });

  it("names the problem in a banner that warns without blocking", () => {
    const html = renderEngineWarningBanner({ found: true, warning: WARNING, source: "chosen" });
    expect(html).toContain(WARNING);
    expect(html).toContain('role="status"');
    expect(html).toContain('data-action="open-app-settings"');
    // A warning, not a refusal: nothing is disabled.
    expect(html).not.toContain("disabled");
  });

  it("offers the built-in engine back only when the user's choice replaced it", () => {
    const chosen = { found: true, warning: WARNING, source: "chosen", bundledAvailable: true };
    expect(renderEngineWarningBanner(chosen)).toContain('data-action="use-bundled-emulator"');
    expect(renderEngineWarningBanner({ ...chosen, bundledAvailable: false }))
      .not.toContain("use-bundled-emulator");
    expect(renderEngineWarningBanner({ ...chosen, source: "environment" }))
      .not.toContain("use-bundled-emulator");
  });

  it("escapes the backend's sentence", () => {
    const html = renderEngineWarningBanner({ found: true, warning: "<b>x</b>" });
    expect(html).toContain("&lt;b&gt;x&lt;/b&gt;");
    expect(html).not.toContain("<b>x</b>");
  });
});

describe("quarantine banner", () => {
  it("says what macOS did and what the button does, without mechanism words", () => {
    const html = renderQuarantineBanner();
    expect(html).toContain(QUARANTINE_EXPLANATION);
    expect(html).toContain("Clear Quarantine removes that mark.");
    expect(html).not.toMatch(/binary|Gatekeeper/);
  });

  it("does not say the mark stops SheepShaver, because a marked engine starts", () => {
    expect(QUARANTINE_EXPLANATION).not.toMatch(/usually stops|will not start|cannot start/);
    expect(QUARANTINE_EXPLANATION).toContain("The engine built into SheepStation starts anyway.");
  });

  it("is announced and named, and hides its warning glyph from screen readers", () => {
    const html = renderQuarantineBanner();
    expect(html).toContain('role="status"');
    expect(html).toContain('aria-label="Emulator engine quarantined"');
    expect(html).toContain('<span aria-hidden="true">⚠ </span>');
  });

  it("keeps the action hook and the label the clean-Mac test cites", () => {
    expect(renderQuarantineBanner()).toContain('data-action="clear-quarantine">Clear Quarantine</button>');
  });
});
