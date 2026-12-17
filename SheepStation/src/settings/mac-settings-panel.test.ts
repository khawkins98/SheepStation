import { beforeAll, describe, expect, it, vi } from "vitest";
import { renderMacSettingsPanel } from "./mac-settings-panel.ts";

/**
 * Pure renderer tests for the standalone Mac Settings window (`configuration-<id>`), covering
 * running/stopped presentation and note deduplication without needing a live guest.
 */

beforeAll(() => {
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

const SECTIONS = [
  ["general", "Mac Name", "⌂", "This Mac"],
  ["memory", "Mac Memory", "▥", "Hardware"],
  ["system-disk", "Drive 1 · System Disk", "▤", "Hardware"],
  ["work-disk", "Drive 2 · Work Disk", "▤", "Hardware"],
  ["optical", "CD/DVD", "◎", "Hardware"],
  ["shared-folder", "Shared Folders", "▱", "Connectivity"],
  ["input", "Mouse & Keyboard", "↖", "Hardware"],
  ["network", "Networking", "⇄", "Connectivity"],
  ["sound", "Sound", "♪", "Hardware"],
  ["display", "Display", "▣", "Hardware"],
  ["pram", "PRAM", "◇", "Hardware"],
  ["unclassic", "UnClassic", "▣", "Connectivity"],
  ["storage", "Storage & Recovery", "▤", "Support"],
  ["compatibility", "ROM & Compatibility", "◇", "Support"],
  ["advanced", "Advanced", "⚙", "Support"],
  ["debug", "Diagnostics", "◇", "Support"],
] as const;

function panel(isRunning: boolean, chosen = "general"): string {
  return renderMacSettingsPanel(isRunning, {
    sections: SECTIONS,
    chosen,
    summary: (section) => `summary-${section}`,
    content: (section) => `<div data-body="${section}">body of ${section}</div>`,
  });
}

function tabs(html: string): string[] {
  return [...html.matchAll(/data-section="([a-z-]+)"/g)].map((m) => m[1]);
}

describe("the standalone Mac Settings panel while a Mac is stopped", () => {
  it("offers every section and renders the Setting/Value table header without a drawer header", () => {
    const html = panel(false);
    expect(tabs(html)).toEqual(SECTIONS.map(([k]) => k));
    expect(html).toContain("<span>Setting</span><span>Value</span>");
    expect(html).not.toContain("console-settings__header");
    expect(html).not.toContain("console-settings__blocked");
    expect(html).not.toContain("console-settings__note");
    expect(html).toContain("summary-general");
  });
});

describe("the standalone Mac Settings panel while a Mac is running", () => {
  it("keeps every section reachable so locked pages and their explanations stay inspectable", () => {
    const html = panel(true);
    expect(tabs(html)).toEqual(SECTIONS.map(([k]) => k));
    expect(html).not.toContain("console-settings__blocked");
  });

  it("explains partly-live and next-start sections once, and omits noise on live pages", () => {
    expect(panel(true, "general")).not.toContain("console-settings__note");
    const display = panel(true, "display");
    expect(display).toContain("console-settings__note");
    expect(display).toContain("need this Mac shut down");
    const debug = panel(true, "debug");
    expect(debug).toContain("console-settings__note");
    expect(debug).toContain("next time this Mac starts");
    expect(debug).toContain('data-body="debug"');
  });

  it("falls back to the first section if the chosen section is absent", () => {
    const withoutDebug = SECTIONS.filter(([key]) => key !== "debug");
    const html = renderMacSettingsPanel(true, {
      sections: withoutDebug,
      chosen: "debug",
      content: (section) => `<div data-body="${section}">body of ${section}</div>`,
    });
    expect(html).not.toContain('data-body="debug"');
    expect(html).toContain('data-body="general"');
    expect([...html.matchAll(/aria-current="page"/g)]).toHaveLength(1);
    expect([...html.matchAll(/data-body="/g)]).toHaveLength(1);
  });

  it("escapes markup in section labels and summaries", () => {
    const html = renderMacSettingsPanel(false, {
      sections: [["general", "<img src=x>", "⌂", "This Mac"]],
      chosen: "general",
      summary: () => "<script>alert(1)</script>",
      content: () => "",
    });
    expect(html).not.toContain("<img src=x>");
    expect(html).not.toContain("<script>");
  });
});

describe("specific hardware lock notices", () => {
  it("keeps the concrete explanation instead of adding a second generic shutdown note", () => {
    const content = vi.fn(() => '<p class="configuration-lock-note" id="memory-lock-note">Shut down this Mac to change memory.</p>');
    const html = renderMacSettingsPanel(true, { sections: SECTIONS, chosen: "advanced", content });
    expect(content).toHaveBeenCalledTimes(1);
    expect(html).toContain('id="memory-lock-note"');
    expect(html).not.toContain('class="console-settings__note"');
    expect([...html.matchAll(/configuration-lock-note/g)]).toHaveLength(1);
  });
});
