/**
 * The wizard's file-choosing drop zones (#2573).
 *
 * Each zone is a real <button>, so it is already focusable and already a button to assistive
 * technology. It used to also carry `role="button" tabindex="0"`, which restates both and invites
 * a later edit to turn it into a div that keeps "working" for the mouse only. The emoji icon is
 * decoration: without aria-hidden the button's name began "file folder", "optical disc" or
 * "floppy disk" before the words that say what it does.
 *
 * `inner` is trusted markup supplied by the caller (it escapes file names itself), because some
 * zones carry a verdict badge inside the button.
 *
 * Affordance (maintainer dogfood, 2026-10-25): with no background of its own the zone took
 * WebKit's default grey button fill and read as a disabled control. It now carries a tinted fill
 * and an accent dashed border, plus a "Choose File…" pill and "or drag it here" for the full-size
 * zones. The pill is a styled <span>, not a <button>: the whole zone is already the button, and a
 * button inside a button is invalid HTML that WebKit splits apart. The pill's words stay in the
 * zone's accessible name (WCAG 2.5.3 label-in-name: "click Choose File" in Voice Control must hit
 * the zone); only "or drag it here" is aria-hidden, since dragging is not an assistive action. Small zones (the optional CD in the Old World path and Mac settings) keep their
 * one-line form; `chooseLabel` changes the pill's wording ("Choose Another…" once a file is set).
 */
export function renderDropZone(options: {
  action: string;
  icon?: string;
  inner: string;
  small?: boolean;
  chooseLabel?: string;
}): string {
  const icon = options.icon ? `<div class="drop-icon" aria-hidden="true">${options.icon}</div>` : "";
  const affordance = options.small
    ? ""
    : `<div class="drop-affordance"><span class="drop-choose">${options.chooseLabel ?? "Choose File…"}</span><span class="drop-or" aria-hidden="true">or drag it here</span></div>`;
  return `<button class="drop-zone${options.small ? " small" : ""}" data-action="${options.action}">
            ${icon}
            ${options.inner}
            ${affordance}
          </button>`;
}
