import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import sectionsTs from "../settings/sections.ts?raw";
import stylesCss from "../styles.css?raw";
import { renderDisclosure } from "./disclosure.ts";

describe("shared disclosure (item 3)", () => {
  it("renders one class and structure for every fold", () => {
    const html = renderDisclosure({ summary: "More", body: "<p>x</p>", className: "a  b", attrs: "data-x", open: true });
    expect(html).toBe('<details class="disclosure a b" data-x open><summary class="disclosure__summary">More</summary><p>x</p></details>');
    expect(renderDisclosure({ summary: "S", body: "" })).toBe('<details class="disclosure"><summary class="disclosure__summary">S</summary></details>');
  });

  it("is the only way the app writes a <details>", () => {
    for (const [name, src] of [["main.ts", mainTs], ["sections.ts", sectionsTs]] as const) {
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
