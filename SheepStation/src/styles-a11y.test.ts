import { describe, expect, it } from "vitest";
import stylesCss from "./styles.css?raw";
import workspaceCss from "./workspace.css?raw";
import editorCss from "./settings/settings-editor.css?raw";
import libraryViewTs from "./library/library-view.ts?raw";

function rule(css: string, selector: string): string {
  const escaped = selector.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const match = css.match(new RegExp(`(?:^|\\n)${escaped} \\{([^}]*)\\}`));
  if (!match) throw new Error(`no rule for ${selector}`);
  return match[1];
}

describe("styles accessibility and zoom scaling", () => {
  it("defines prefers-contrast: more rules after workspace.css base/light body tokens", () => {
    expect(stylesCss).toMatch(/@media \(prefers-contrast: more\)/);
    expect(stylesCss).toMatch(/\.inspector-toolbar__tab:focus-visible/);
    const lightIdx = workspaceCss.indexOf("@media (prefers-color-scheme: light)");
    const contrastIdx = workspaceCss.indexOf("@media (prefers-contrast: more)");
    const contrastLightIdx = workspaceCss.indexOf(
      "@media (prefers-contrast: more) and (prefers-color-scheme: light)",
    );
    expect(lightIdx).toBeGreaterThan(-1);
    expect(contrastIdx).toBeGreaterThan(lightIdx);
    expect(contrastLightIdx).toBeGreaterThan(contrastIdx);
  });

  it("defines --ss-zoom with relative root font scaling and non-clipping viewport containers", () => {
    const rootRule = rule(stylesCss, ":root");
    expect(rootRule).toMatch(/--ss-zoom:\s*1;/);
    expect(rootRule).toMatch(/font-size:\s*calc\((?:100%|16px)\s*\*\s*var\(--ss-zoom\)\);/);

    const bodyRule = rule(stylesCss, "body");
    expect(bodyRule).toMatch(/font-size:\s*[0-9.]+rem;/);
    expect(bodyRule).not.toMatch(/overflow:\s*hidden;/);
    expect(bodyRule).toMatch(/overflow:\s*auto;/);

    const appRule = rule(stylesCss, "#app");
    expect(appRule).not.toMatch(/overflow:\s*hidden;/);
    expect(appRule).toMatch(/overflow:\s*auto;/);
  });

  it("matches empty-library copy to the New Mac… toolbar button", () => {
    expect(libraryViewTs).toContain("Click New Mac… to set up Mac OS 9.2.2.");
    expect(libraryViewTs).toMatch(/data-action="wizard"[^>]*>New Mac…<\/button>/);
  });

  it("suppresses focus rings on non-interactive programmatically focused headings", () => {
    expect(stylesCss).toMatch(
      /:is\(h1, h2, h3\)\[tabindex="-1"\]:focus,\s*#wizard-step-title:focus\s*\{\s*outline:\s*none;\s*\}/,
    );
  });

  it("lets the New Mac cards shrink to their text, so all three fit the assistant window", () => {
    // .target-card is declared later with a 176px minimum and wins over .assistant-method at equal
    // specificity, which pushed the third card out of a 600 x 660 window.
    expect(rule(stylesCss, ".target-card")).toMatch(/min-height:\s*176px;/);
    expect(rule(stylesCss, ".assistant-method.target-card")).toMatch(/min-height:\s*56px;/);
  });

  it("keeps the 9.3 upgrade buttons in view while the packages scroll behind them", () => {
    const actions = rule(stylesCss, ".upgrade-wizard__actions");
    expect(actions).toMatch(/position:\s*sticky;/);
    expect(actions).toMatch(/bottom:\s*0;/);
    expect(actions).toMatch(/background:\s*var\(--ss-surface\);/);
    // The body's own bottom padding would leave a gap under the buttons, and a focused package
    // must not scroll to a place the buttons cover.
    const body = rule(stylesCss, ".upgrade-wizard-panel .modal-panel__body");
    expect(body).toMatch(/padding-bottom:\s*0;/);
    expect(body).toMatch(/scroll-padding-bottom:\s*\d+px;/);
  });

  it("sizes Mac Settings sidebar wide enough for '256 MB · Follow Mac OS'", () => {
    const nav = rule(workspaceCss, "body .configuration-window .console-settings__nav");
    const tab = rule(workspaceCss, "body .configuration-window .console-settings__tab");
    const navWidth = Number(nav.match(/width:\s*(\d+)px;/)?.[1] ?? 0);
    const cols = tab.match(/grid-template-columns:\s*(\d+)px\s+(\d+)px\s+minmax\(0,\s*1fr\);/);
    const gap = Number(tab.match(/gap:\s*(\d+)px;/)?.[1] ?? 0);
    expect(cols).not.toBeNull();
    // nav padding (8px) + tab padding (16px) + icon + label + two gaps
    const valueWidth = navWidth - 8 - 16 - Number(cols![1]) - Number(cols![2]) - 2 * gap;
    expect(valueWidth).toBeGreaterThanOrEqual(140);
  });

  it("constrains snapshots panel and rows inside the narrow Library detail pane", () => {
    for (const selector of [
      ".snapshots-panel",
      ".snapshots-panel__list",
      ".snapshot-row",
      ".snapshots-panel__toggle",
    ]) {
      const body = rule(stylesCss, selector);
      expect(body).toMatch(/min-width:\s*0;/);
      expect(body).toMatch(/max-width:\s*100%;/);
      expect(body).toMatch(/box-sizing:\s*border-box;/);
    }
    expect(rule(stylesCss, ".snapshots-panel")).toMatch(/grid-template-columns:\s*minmax\(0,\s*1fr\);/);
    expect(rule(stylesCss, ".snapshots-panel__list")).toMatch(/grid-template-columns:\s*minmax\(0,\s*1fr\);/);
    expect(rule(stylesCss, ".snapshot-row__actions")).toMatch(/flex-wrap:\s*wrap;/);
  });

  it("wraps revealed MCP tokens and expands the Client Paired modal height", () => {
    const tokenRule = rule(stylesCss, "#mcp-revealed-token");
    expect(tokenRule).toMatch(/white-space:\s*pre-wrap;/);
    expect(tokenRule).toMatch(/overflow-wrap:\s*anywhere;/);
    const panelRule = rule(stylesCss, "#mcp-token-reveal-modal .modal-panel");
    expect(panelRule).toMatch(/max-height:\s*min\(92vh,\s*680px\);/);
  });

  it("stacks Display settings form rows so Follow Window Size select never clips", () => {
    expect(workspaceCss).toMatch(
      /body \.configuration-window \.configuration-content--display \.settings-editor-content \.form-group:has\(> label\[for\]\),[\s\S]*?grid-template-columns:\s*minmax\(0,\s*1fr\);/,
    );
    expect(
      rule(workspaceCss, "body .configuration-window .configuration-content--display .settings-editor-content select.input"),
    ).toMatch(/padding-right:\s*28px;/);
  });

  it("moves settings fields between columns with a variable, never a competing grid-column rule", () => {
    // The production CSS build merges selector lists into :is(), so a literal override can lose.
    const columns = [...`${editorCss}\n${workspaceCss}`.matchAll(/settings-editor-content[^{}]*\{[^}]*grid-column:\s*([^;]+);/g)].map((m) => m[1]);
    expect(columns).toEqual(["var(--field-column)"]);
  });
});
