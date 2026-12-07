/** Read-only poll: DOM/style writes here can mask WebKit invalidation failures.
 * Resolve color probes before this observer starts; a changed theme refuses scoring.
 */
export function collectSystemIdleSample() {
  const node = document.querySelector<HTMLElement>('[data-device-activity="system"]');
  const icon = node?.querySelector<HTMLElement>(".console-device-status__icon");
  const svg = icon?.querySelector("svg");
  const state = window as unknown as { __consoleActivityNodes?: WeakMap<Element, number>; __consoleActivityNodeSequence?: number };
  state.__consoleActivityNodes ??= new WeakMap();
  if (node && !state.__consoleActivityNodes.has(node)) {
    state.__consoleActivityNodeSequence = (state.__consoleActivityNodeSequence ?? 0) + 1;
    state.__consoleActivityNodes.set(node, state.__consoleActivityNodeSequence);
  }
  const theme = getComputedStyle(document.documentElement);
  return {
    label: node?.querySelector<HTMLElement>("[data-activity-label]")?.textContent || "",
    active: Boolean(node?.classList.contains("console-device-status--active")),
    events: Number(node?.dataset.activityEvents || "0"),
    color: icon ? getComputedStyle(icon).color : "",
    svgColor: svg ? getComputedStyle(svg).color : "",
    themeKey: JSON.stringify([matchMedia("(prefers-color-scheme: light)").matches,
      theme.getPropertyValue("--ss-text-dim"), theme.getPropertyValue("--ss-accent")]),
    wall: Date.now(), nodeIdentity: node ? state.__consoleActivityNodes.get(node)! : 0,
  };
}
