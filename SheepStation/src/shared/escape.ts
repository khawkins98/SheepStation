/**
 * HTML escaping and the narrow Markdown subset the in-app FAQ uses.
 *
 * Moved out of main.ts unchanged (#814). escapeHtml is the most-used helper in the frontend --
 * 40-odd call sites in the Inspector alone -- so it has to exist as a module before anything
 * larger can be extracted.
 */

/**
 * Pure character-level HTML escaping safe for both text nodes and quoted attributes.
 * Does not rely on `document`, so callers and tests work without a DOM.
 */
export function escapeHtml(val: unknown): string {
  const str = val == null ? "" : String(val);
  return str
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;")
    .replace(/'/g, "&#39;");
}

/** Escape HTML attribute values (same quote-safe character set as `escapeHtml`). */
export function escapeAttr(val: unknown): string {
  return escapeHtml(val);
}

/**
 * Escape a value for safe interpolation inside a CSS attribute selector (`[data-x="..."]`).
 * Delegates to `CSS.escape` when available and falls back to CSSOM-compatible escaping
 * when running in a plain-Node test environment without global `CSS`.
 */
export function escapeCssValue(val: unknown): string {
  const str = val == null ? "" : String(val);
  if (typeof CSS !== "undefined" && typeof CSS.escape === "function") {
    return CSS.escape(str);
  }
  let out = "";
  for (let i = 0; i < str.length; i++) {
    const code = str.charCodeAt(i);
    if (code === 0x0000) {
      out += "\ufffd";
      continue;
    }
    if (
      (code >= 0x0001 && code <= 0x001f) ||
      code === 0x007f ||
      (i === 0 && code >= 0x0030 && code <= 0x0039) ||
      (i === 1 && code >= 0x0030 && code <= 0x0039 && str.charCodeAt(0) === 0x002d)
    ) {
      out += `\\${code.toString(16)} `;
      continue;
    }
    if (i === 0 && str.length === 1 && code === 0x002d) {
      out += `\\${str[i]}`;
      continue;
    }
    if (
      code >= 0x0080 ||
      code === 0x002d ||
      code === 0x005f ||
      (code >= 0x0030 && code <= 0x0039) ||
      (code >= 0x0041 && code <= 0x005a) ||
      (code >= 0x0061 && code <= 0x007a)
    ) {
      out += str[i];
      continue;
    }
    out += `\\${str[i]}`;
  }
  return out;
}

// Minimal, safe Markdown -> HTML for FAQ.md: escapes everything first, then only
// recognises the small subset this project's docs actually use (#, ##, -, **bold**,
// [text](url), blank-line paragraphs). Not a general-purpose renderer -- deliberately
// narrow so there's no injection surface beyond escapeHtml's own guarantee.
/**
 * Strip a document preamble aimed at contributors rather than readers.
 *
 * `docs/FAQ.md` is a repository file that is also rendered into the Help panel, so it opens with
 * its own `# H1` and a paragraph explaining where the file lives in the repo. Shown in the panel
 * that already carries the title, that produced a duplicate heading followed by "lives here in the
 * repo" as the first thing a stuck user read.
 *
 * Only a leading H1 and the paragraph immediately after it are dropped, and only when the H1 is the
 * first non-empty line. A FAQ that starts with a question is left exactly as written.
 */
export function stripDocumentPreamble(md: string): string {
  const lines = md.split("\n");
  let i = 0;
  while (i < lines.length && lines[i].trim() === "") i += 1;
  if (i >= lines.length || !/^# /.test(lines[i])) return md;
  i += 1;
  while (i < lines.length && lines[i].trim() === "") i += 1;
  // The preamble paragraph runs to the next blank line; a following heading means there was none.
  while (i < lines.length && lines[i].trim() !== "" && !/^#{1,6} /.test(lines[i])) i += 1;
  return lines.slice(i).join("\n");
}

/**
 * The Help panel's Markdown subset: headings, `- ` lists, **bold**, `code`, and http(s) links.
 *
 * Paragraphs and list items follow Markdown's own rule: a line break inside one is a soft wrap,
 * so consecutive lines join into one element and only a blank line (or a new heading or bullet)
 * ends it. docs/FAQ.md is hard-wrapped at ~100 columns, and rendering each source line as its own
 * <p> showed users ragged half-sentences with paragraph gaps in mid-sentence.
 */
export function renderMiniMarkdown(md: string): string {
  const inline = (s: string): string =>
    escapeHtml(s)
      .replace(/`([^`]+)`/g, "<code>$1</code>")
      .replace(/\*\*(.+?)\*\*/g, "<strong>$1</strong>")
      // Quotes/whitespace cannot enter an href attribute. Text-node escaping
      // alone does not escape quotes, so accepting them here would add attributes.
      .replace(/\[([^\]]+)\]\((https?:\/\/[^\s)"']+)\)/g,
        '<a href="$2" target="_blank" rel="noopener noreferrer">$1</a>')
      .replace(/\[([^\]]+)\]\((#[a-zA-Z0-9_-]+)\)/g, '<a href="$2">$1</a>');

  const html: string[] = [];
  let listOpen = false;
  // The block being accumulated: its tag and its source lines, joined with spaces on flush so
  // inline markup that spans a wrap (a link or **bold** split across lines) still matches.
  let block: { tag: "p" | "li"; lines: string[] } | null = null;
  const flush = () => {
    if (block) html.push(`<${block.tag}>${inline(block.lines.join(" "))}</${block.tag}>`);
    block = null;
  };
  const closeList = () => {
    flush();
    if (listOpen) {
      html.push("</ul>");
      listOpen = false;
    }
  };

  for (const raw of md.split("\n")) {
    const line = raw.trimEnd();
    const heading = line.match(/^(#{1,3}) (.*)$/);
    if (heading) {
      closeList();
      const level = heading[1].length;
      html.push(`<h${level}>${inline(heading[2])}</h${level}>`);
    } else if (/^- /.test(line)) {
      flush();
      if (!listOpen) {
        html.push("<ul>");
        listOpen = true;
      }
      block = { tag: "li", lines: [line.slice(2)] };
    } else if (line.trim() === "") {
      closeList();
    } else if (block) {
      // Continuation of the current paragraph or list item (indented or not).
      block.lines.push(line.trim());
    } else {
      closeList();
      block = { tag: "p", lines: [line] };
    }
  }
  closeList();
  return html.join("\n");
}
