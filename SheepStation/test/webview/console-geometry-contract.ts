export interface ConsoleGeometrySnapshot {
  label: string;
  scaleBefore: number;
  scaleAfter: number;
  scaleDuring: number;
  outer: { width: number; height: number };
  inner: { width: number; height: number };
  webview: { width: number; height: number; devicePixelRatio: number };
}

/** Physical backing pixels may change across displays; the user's window is in points.
 * Bracket reads refuse torn display transitions rather than normalize an unknown scale.
 * CSS independently witnesses size: a convenient divisor cannot conceal real growth.
 */
export function logicalConsoleGeometry(snapshot: ConsoleGeometrySnapshot) {
  const { scaleBefore: scale, scaleAfter, scaleDuring, outer, inner, webview, label } = snapshot;
  if (!outer || !inner || !webview) throw new Error("FATAL-HARNESS: missing Console geometry");
  const positive = [scale, scaleAfter, scaleDuring, outer.width, outer.height, inner.width, inner.height,
    webview.width, webview.height, webview.devicePixelRatio];
  if (!label || positive.some((value) => !Number.isFinite(value) || value <= 0)
      || scale !== scaleAfter || scale !== scaleDuring || Math.abs(webview.devicePixelRatio - scale) > 0.01
      || Math.abs(inner.width / scale - webview.width) > 1
      || inner.height / scale < webview.height - 1) {
    throw new Error("FATAL-HARNESS: uncertain Console geometry snapshot");
  }
  return { width: outer.width / scale, height: outer.height / scale,
    viewportWidth: webview.width, viewportHeight: webview.height,
    chromeHeight: inner.height / scale - webview.height };
}

export function requirePreservedConsoleGeometry(before: ConsoleGeometrySnapshot, after: ConsoleGeometrySnapshot) {
  const first = logicalConsoleGeometry(before);
  const last = logicalConsoleGeometry(after);
  if (before.label !== after.label) throw new Error("FATAL-HARNESS: Console window identity changed");
  // One logical pixel accommodates native backing-pixel rounding at fractional scale.
  // Both outer bounds and the independent CSS viewport must remain within that limit.
  if ((Object.keys(first) as Array<keyof typeof first>).some((key) => Math.abs(first[key] - last[key]) > 1)) {
    throw new Error(`Manual resolution changed logical Console geometry: ${JSON.stringify({ before: first, after: last })}`);
  }
  return { before: first, after: last };
}
