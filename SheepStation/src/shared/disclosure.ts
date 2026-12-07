/**
 * The one disclosure ("fold-out") control used across SheepStation (dogfood roundup item 3).
 *
 * The app had four hand-written `<details>` looks: a grey boxed `.expert-fold` with a small text
 * triangle, a blue link-style `.help-disclosure` with the browser's own marker, a boxed
 * `.planned-capabilities` row and an unstyled catalogue "why". Side by side on the wizard's Boot
 * Media step they read as two different kinds of control. Every fold now comes from here and gets
 * the `.disclosure` style, so a new fold cannot pick a fifth look by accident.
 *
 * `className` is for LAYOUT hooks only (spacing, a badge's position); the look belongs to
 * `.disclosure` in styles.css. `summary`, `body` and `attrs` are trusted HTML: callers escape any
 * user text before passing it, exactly as they did when they wrote the `<details>` inline.
 */
export interface DisclosureOptions {
  summary: string;
  body: string;
  /** Layout-only extra classes. */
  className?: string;
  /** Extra attributes, e.g. `data-installer-help` or a computed `open`. */
  attrs?: string;
  open?: boolean;
}

export function renderDisclosure(options: DisclosureOptions): string {
  const classes = ["disclosure", ...(options.className ?? "").split(/\s+/).filter(Boolean)].join(" ");
  const attrs = [options.attrs?.trim(), options.open ? "open" : ""].filter(Boolean).join(" ");
  return `<details class="${classes}"${attrs ? ` ${attrs}` : ""}>`
    + `<summary class="disclosure__summary">${options.summary}</summary>`
    + `${options.body}</details>`;
}
