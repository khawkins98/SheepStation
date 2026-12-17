import { describe, expect, it } from "vitest";
import stylesCss from "./styles.css?raw";
import workspaceCss from "./workspace.css?raw";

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
});
