import { beforeAll, describe, expect, it, vi } from "vitest";
import { renderMiniMarkdown } from "./escape";

beforeAll(() => {
  // escapeHtml delegates to a browser text node; supply that one contract (a <div>'s innerHTML
  // escapes &, < and >, not quotes) rather than a whole DOM, as settings/sections.test.ts does.
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;");
        },
      };
    },
  });
});

describe("renderMiniMarkdown", () => {
  it("renders safe FAQ fragments without allowing quoted URL attributes", () => {
    expect(renderMiniMarkdown("[Initialize](#initializing-a-blank-system-disk)"))
      .toBe('<p><a href="#initializing-a-blank-system-disk">Initialize</a></p>');
    expect(renderMiniMarkdown('[x](https://example.org/" onclick="alert)')).not.toContain("<a ");
    expect(renderMiniMarkdown('[x](#bad" onclick="alert)')).not.toContain("<a ");
  });
  it("joins a hard-wrapped paragraph into one <p>", () => {
    expect(renderMiniMarkdown("Use universal Mac OS 9.2.2. NewSheep is designed\naround that release.\n"))
      .toBe("<p>Use universal Mac OS 9.2.2. NewSheep is designed around that release.</p>");
  });

  it("ends a paragraph only at a blank line or a new block", () => {
    expect(renderMiniMarkdown("One\ntwo\n\nThree\n### Four\nFive"))
      .toBe("<p>One two</p>\n<p>Three</p>\n<h3>Four</h3>\n<p>Five</p>");
  });

  it("joins an indented continuation into its list item", () => {
    expect(renderMiniMarkdown("- **Old World** covers System 7.5\n  through Mac OS 9.0.4.\n- **New World** targets a G4."))
      .toBe("<ul>\n<li><strong>Old World</strong> covers System 7.5 through Mac OS 9.0.4.</li>\n"
        + "<li><strong>New World</strong> targets a G4.</li>\n</ul>");
  });

  it("matches a link split across a wrap", () => {
    expect(renderMiniMarkdown("See [the\nguide](https://example.org/x)."))
      .toBe('<p>See <a href="https://example.org/x" target="_blank" rel="noopener noreferrer">the guide</a>.</p>');
  });

  it("renders inline code and still escapes HTML", () => {
    expect(renderMiniMarkdown("The `system.dsk` file <b>stays</b>."))
      .toBe("<p>The <code>system.dsk</code> file &lt;b&gt;stays&lt;/b&gt;.</p>");
  });

  it("does not turn non-http links into anchors", () => {
    expect(renderMiniMarkdown("[x](javascript:alert(1))")).not.toContain("<a ");
  });
});
