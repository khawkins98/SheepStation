import { describe, expect, it } from "vitest";
import stylesCss from "./styles.css?raw";

function rule(css: string, selector: string): string {
  const escaped = selector.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
  const match = css.match(new RegExp(`(?:^|\\n)${escaped} \\{([^}]*)\\}`));
  if (!match) throw new Error(`no rule for ${selector}`);
  return match[1];
}

describe("styles accessibility and zoom scaling", () => {
  it("defines prefers-contrast: more rules for borders, text contrast, and focus rings", () => {
    expect(stylesCss).toMatch(/@media \(prefers-contrast: more\)/);
    expect(stylesCss).toMatch(/\.inspector-toolbar__tab:focus-visible/);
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
});
