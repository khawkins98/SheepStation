import { afterEach, describe, expect, it, vi } from "vitest";
import { escapeAttr, escapeCssValue, escapeHtml, renderMiniMarkdown } from "./escape";

describe("escapeHtml and escapeAttr", () => {
  afterEach(() => {
    vi.unstubAllGlobals();
  });

  it("escapes HTML and quotes without requiring a DOM document", () => {
    expect(typeof document).toBe("undefined");
    const raw = `& < > " '`;
    expect(escapeHtml(raw)).toBe("&amp; &lt; &gt; &quot; &#39;");
    expect(escapeAttr(raw)).toBe("&amp; &lt; &gt; &quot; &#39;");
  });

  it("blocks single- and double-quoted attribute breakouts", () => {
    const payload = `"' autofocus onfocus='alert(1)'`;
    expect(escapeHtml(payload)).toBe("&quot;&#39; autofocus onfocus=&#39;alert(1)&#39;");
    expect(escapeAttr(payload)).toBe("&quot;&#39; autofocus onfocus=&#39;alert(1)&#39;");
  });

  it("safely coerces nullish, numeric, and non-string values without throwing", () => {
    expect(escapeHtml(null)).toBe("");
    expect(escapeHtml(undefined)).toBe("");
    expect(escapeHtml(0)).toBe("0");
    expect(escapeHtml(42)).toBe("42");
    expect(escapeHtml(false)).toBe("false");
    expect(escapeAttr(null)).toBe("");
    expect(escapeAttr(123)).toBe("123");
    expect(escapeHtml({ toString: () => "<tag>" })).toBe("&lt;tag&gt;");
  });

  it("escapes CSS attribute selector values with and without global CSS.escape", () => {
    expect(typeof CSS).toBe("undefined");
    expect(escapeCssValue(null)).toBe("");
    expect(escapeCssValue(`foo"bar]baz\\qux`)).toBe(`foo\\"bar\\]baz\\\\qux`);
    expect(escapeCssValue("1abc")).toBe("\\31 abc");
    expect(escapeCssValue("a\nb")).toBe("a\\a b");

    const nativeEscape = vi.fn((s: string) => `native:${s}`);
    vi.stubGlobal("CSS", { escape: nativeEscape });
    expect(escapeCssValue('x"y')).toBe('native:x"y');
    expect(nativeEscape).toHaveBeenCalledWith('x"y');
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
