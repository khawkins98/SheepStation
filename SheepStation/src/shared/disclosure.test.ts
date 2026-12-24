import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import catalogModalTs from "../library/catalog-modal.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import libraryViewTs from "../library/library-view.ts?raw";
import mediaModalsTs from "../library/media-modals.ts?raw";
import consoleControllerTs from "../sdl3-console/console-controller.ts?raw";
import appSettingsTs from "../settings-window/app-settings.ts?raw";
import macSettingsTs from "../settings-window/mac-settings.ts?raw";
import sectionsTs from "../settings/sections.ts?raw";
import wizardActionsTs from "../wizard/wizard-actions.ts?raw";
import wizardViewTs from "../wizard/wizard-view.ts?raw";
import stylesCss from "../styles.css?raw";
import { renderDisclosure } from "./disclosure.ts";

describe("shared disclosure (item 3)", () => {
  it("renders one class and structure for every fold", () => {
    const html = renderDisclosure({ summary: "More", body: "<p>x</p>", className: "a  b", attrs: "data-x", open: true });
    expect(html).toBe('<details class="disclosure a b" data-x open><summary class="disclosure__summary">More</summary><p>x</p></details>');
    expect(renderDisclosure({ summary: "S", body: "" })).toBe('<details class="disclosure"><summary class="disclosure__summary">S</summary></details>');
  });

  it("is the only way the app writes a <details>", () => {
    for (const [name, src] of [
      ["main.ts", mainTs],
      ["catalog-modal.ts", catalogModalTs],
      ["library-actions.ts", libraryActionsTs],
      ["library-view.ts", libraryViewTs],
      ["media-modals.ts", mediaModalsTs],
      ["console-controller.ts", consoleControllerTs],
      ["app-settings.ts", appSettingsTs],
      ["mac-settings.ts", macSettingsTs],
      ["sections.ts", sectionsTs],
      ["wizard-actions.ts", wizardActionsTs],
      ["wizard-view.ts", wizardViewTs],
    ] as const) {
      const code = src.replace(/\/\/.*$/gm, "").replace(/\/\*[\s\S]*?\*\//g, "");
      expect(code, `${name} writes a raw <details>`).not.toMatch(/<details\b/);
    }
  });

  it("keeps none of the old per-fold looks", () => {
    for (const old of [".expert-fold", ".help-disclosure", ".planned-capabilities summary {", ".catalog-linkout__why summary"]) {
      expect(stylesCss).not.toContain(old);
    }
    expect(stylesCss).toMatch(/\.disclosure > summary \{/);
  });
});
