import { describe, expect, it } from "vitest";
import {
  creditsAsText,
  filterThirdPartyPackages,
  renderAcknowledgementsBody,
  renderAcknowledgementsPackagesHtml,
  renderAcknowledgementsSearchStatus,
  type ThirdPartyAcknowledgements,
} from "./acknowledgements.ts";

const PACKAGED_FIXTURE: ThirdPartyAcknowledgements = {
  packaged: true,
  credits: "## Code we adapted\n- **Isaac Braud**, [SheepRazor](https://example.org/x): `<OpenGL>`\n",
  readme: "SheepStation Third-Party Licences\nSDL3 (Zlib)\n",
  manifest: {
    schema: 1,
    cargoTarget: "aarch64-apple-darwin",
    cargo: [
      {
        name: "serde",
        version: "1.0.228",
        licence: "MIT OR Apache-2.0",
        dir: "rust/serde-1.0.228",
        files: ["LICENSE-MIT", "LICENSE-APACHE"],
        overrideLicence: null,
      },
      {
        name: "tauri",
        version: "2.11.2",
        licence: "Apache-2.0 OR MIT",
        dir: "rust/tauri-2.11.2",
        files: ["LICENSE_APACHE-2.0"],
        overrideLicence: null,
      },
    ],
    npm: [
      {
        name: "html2canvas",
        version: "1.4.1",
        licence: "MIT",
        dir: "npm/html2canvas-1.4.1",
        files: ["LICENSE", "NOTICE-SheepStation.txt"],
        overrideLicence: "MIT",
      },
    ],
  },
  warnings: [],
  fallbackMessage: null,
};

describe("acknowledgements viewer", () => {
  it("renders packaged README.txt, Cargo/npm packages, and overrides without data-action", () => {
    const html = renderAcknowledgementsBody(PACKAGED_FIXTURE);
    expect(html).toContain("SheepStation Third-Party Licences");
    expect(html).toContain("SDL3 (Zlib)");
    expect(html).toContain("serde");
    expect(html).toContain("1.0.228");
    expect(html).toContain("html2canvas");
    expect(html).toContain("SPDX override: MIT");
    expect(html).toContain("Rust crates");
    expect(html).toContain("Bundled npm packages");
    expect(html).toContain('data-modal="ack-search"');
    expect(html).toContain('data-modal="ack-search-status"');
    expect(html).toContain('aria-live="polite"');
    expect(html).toContain('<pre class="ack-readme" tabindex="0">');
    expect(html).toContain('data-modal="close"');
    expect(html).not.toContain("data-action");
  });

  it("shows the credits first, as plain text and open, with the bundled index collapsed below it", () => {
    const html = renderAcknowledgementsBody(PACKAGED_FIXTURE);
    expect(html).toContain("Code we adapted\n- Isaac Braud, SheepRazor: &lt;OpenGL&gt;</pre>");
    expect(html.indexOf("(CREDITS.md)")).toBeLessThan(html.indexOf("(README.txt)"));
    expect(html.match(/<details class="ack-readme-wrap" open>/g)).toHaveLength(1);
  });

  it("leaves out section links and source lines, which are only links", () => {
    const credits = [
      "# Credits", "", "[One](#one) · [Two](#two) ·", "[Three](#three)", "", "## One", "",
      "- **Ann**, [proj](https://example.org/p)",
      "  - A timer fix.",
      "    Source: [`a.c`](https://example.org/a.c),",
      "    [`b.c`](https://example.org/b.c).",
      "    Ours: [`c.c`](shared/c.c).",
      "- **Bo**: Source: kept.", "",
    ].join("\n");
    const text = creditsAsText(credits);
    expect(text).toMatch(/^Credits\s+One\n\n- Ann, proj\n  - A timer fix\.\n- Bo: Source: kept\.$/);
  });

  it("replaces the paragraph about links with the page address", () => {
    const text = creditsAsText(
      "Please\n[open an issue](https://e.org/i).\n\nIn the [online version](https://e.org/c), each name\nlinks. \"Ours\" links here.\n\n## Next\n",
    );
    expect(text).toBe("Please\nopen an issue at https://e.org/i.\n\nWith links: https://e.org/c\n\nNext");
  });

  it("opens the bundled index when an older bundle has no credits", () => {
    const html = renderAcknowledgementsBody({ ...PACKAGED_FIXTURE, credits: null });
    expect(html).not.toContain("(CREDITS.md)");
    expect(html).toContain('<details class="ack-readme-wrap" open>');
  });

  it("formats live search status counts cleanly across empty, singular, and plural matches", () => {
    expect(renderAcknowledgementsSearchStatus(PACKAGED_FIXTURE.manifest, "   ")).toBe("");
    expect(renderAcknowledgementsSearchStatus(null, "serde")).toBe("");
    expect(renderAcknowledgementsSearchStatus(PACKAGED_FIXTURE.manifest, "mit")).toBe(
      'Showing 2 Rust crates and 1 npm package matching "mit".',
    );
    expect(renderAcknowledgementsSearchStatus(PACKAGED_FIXTURE.manifest, "serde")).toBe(
      'Showing 1 Rust crate and 0 npm packages matching "serde".',
    );
  });

  it("filters cargo and npm packages by name, version, or licence", () => {
    const filtered = filterThirdPartyPackages(PACKAGED_FIXTURE.manifest, "html2canvas");
    expect(filtered.cargo).toEqual([]);
    expect(filtered.npm.map((p) => p.name)).toEqual(["html2canvas"]);

    const html = renderAcknowledgementsPackagesHtml(PACKAGED_FIXTURE.manifest, "apache");
    expect(html).toContain("serde");
    expect(html).toContain("tauri");
    expect(html).not.toContain("html2canvas");
    expect(html).toContain("No matching packages.");
  });

  it("renders a clean read-only fallback when packaged notices are absent (dev build)", () => {
    const devFallback: ThirdPartyAcknowledgements = {
      packaged: false,
      credits: null,
      readme: null,
      manifest: null,
      warnings: [],
      fallbackMessage:
        "Third-party licence notices are packaged into Contents/Resources/Licenses in release builds.",
    };
    const html = renderAcknowledgementsBody(devFallback);
    expect(html).toContain("Contents/Resources/Licenses");
    expect(html).toContain('data-modal="close"');
    expect(html).not.toContain('data-modal="ack-search"');
    expect(html).not.toContain("data-action");
  });

  it("escapes untrusted text and surfaces manifest parse warnings safely", () => {
    const unsafeData: ThirdPartyAcknowledgements = {
      packaged: true,
      credits: null,
      readme: "<script>alert(1)</script>",
      manifest: null,
      warnings: ["Could not parse <third-party.json>"],
      fallbackMessage: null,
    };
    const html = renderAcknowledgementsBody(unsafeData);
    expect(html).toContain("&lt;script&gt;alert(1)&lt;/script&gt;");
    expect(html).toContain("Could not parse &lt;third-party.json&gt;");
    expect(html).not.toContain("<script>");
  });
});
