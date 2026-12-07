/**
 * Who opened a dialog or menu, and how to find that control again when it closes (#2573).
 *
 * Every overlay in this app hands focus back to the control that opened it. Three of them
 * (the Console decision panels, the status-bar device menus and the Library Actions menu) used
 * to read `document.activeElement` at open. `shared/modal-shell.ts` records, measured, that in
 * this WebKit a click handler still sees `<body>` there: the clicked button takes focus only
 * after the handler returns. So after Cancel or Escape, focus landed on `<body>` and a keyboard
 * or VoiceOver user lost their place. The fix `openModal` already used is to pass the event's
 * target as the opener and to remember a selector, because `render()` usually replaces the
 * button before the overlay closes. This module is that convention, shared, with no DOM access
 * of its own so vitest can pin it.
 */

/** The opener to remember: the one the caller named, else whatever has focus unless it is <body>. */
export function chooseOpener<T>(explicit: T | null | undefined, active: T | null, body: T | null): T | null {
  if (explicit) return explicit;
  // <body> is the absence of an opener, not an opener. "Restoring" focus to it is the bug.
  return active && active !== body ? active : null;
}

/** The identity keys a control carries in this app's markup. */
export interface OpenerIdentity {
  id?: string;
  action?: string;
  dataId?: string;
  volume?: string;
  device?: string;
}

/**
 * A selector that still finds the opening control after `#app` has been rebuilt, or null.
 *
 * The same keys render() uses for its own focus restore: an id if there is one, otherwise
 * data-action narrowed by data-id, data-volume and data-device. data-device is here because the
 * four status-bar device buttons share data-action="device-menu" and one data-id; without it the
 * selector would return the System Disk button after closing the Optical Drive menu.
 * Null when the control has no stable identity: then focus is simply not restored, which is
 * honest, rather than sent to a different button.
 *
 * `escapeIdent` is `CSS.escape` in the app; injected so this stays testable outside a browser.
 */
export function openerSelector(
  identity: OpenerIdentity,
  escapeIdent: (value: string) => string,
): string | null {
  if (identity.id) return `#${escapeIdent(identity.id)}`;
  if (!identity.action) return null;
  const quote = (value: string) => value.replace(/["\\]/g, "\\$&");
  const attr = (name: string, value: string | undefined) =>
    value === undefined ? "" : `[${name}="${quote(value)}"]`;
  return `[data-action="${quote(identity.action)}"]`
    + attr("data-id", identity.dataId)
    + attr("data-volume", identity.volume)
    + attr("data-device", identity.device);
}

/** Just what `setPopupExpanded` touches, so a test can pass a plain object. */
export interface AttributeTarget {
  getAttribute(name: string): string | null;
  setAttribute(name: string, value: string): void;
}

/**
 * Mirror a menu's open state onto the button that opened it.
 *
 * Only a trigger that declares `aria-haspopup` is touched: a right-clicked Library row also opens
 * the Actions menu, and a row is not a menu button, so giving it aria-expanded would announce a
 * state it does not have. Returns whether anything was written.
 *
 * This does not keep the attribute true across a re-render. render() rebuilds the trigger from
 * its template, which says aria-expanded="false"; the menu is usually closed by then anyway,
 * because a click elsewhere dismisses it.
 */
export function setPopupExpanded(trigger: AttributeTarget | null | undefined, expanded: boolean): boolean {
  if (!trigger || !trigger.getAttribute("aria-haspopup")) return false;
  trigger.setAttribute("aria-expanded", expanded ? "true" : "false");
  return true;
}
