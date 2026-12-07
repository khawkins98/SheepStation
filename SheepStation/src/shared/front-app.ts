export const FRONT_APP_PLACEHOLDER = "—";
export const FRONT_APP_TOOLTIP = "Current Mac OS foreground application (advisory sample)";

/**
 * Extract the advisory `frontApp` name from a `rpc_ui_snapshot` payload.
 * Fails closed to `null` on missing, empty, or control-byte values; never
 * falls back to window titles or infers foreground ownership.
 */
export function extractSnapshotFrontApp(snapshot: unknown): string | null {
  if (!snapshot || typeof snapshot !== "object") return null;
  const raw = (snapshot as { frontApp?: unknown }).frontApp;
  if (typeof raw !== "string") return null;
  if (raw.trim().length === 0) return null;
  for (let i = 0; i < raw.length; i += 1) {
    if (raw.charCodeAt(i) < 32) return null;
  }
  return raw;
}

export function parseUiSnapshotFrontApp(rawJson: string): string | null {
  if (!rawJson) return null;
  try {
    const parsed: unknown = JSON.parse(rawJson);
    return extractSnapshotFrontApp(parsed);
  } catch {
    return null;
  }
}

export function formatFrontAppDisplay(frontApp: string | null | undefined): string {
  return frontApp && frontApp.trim().length > 0 ? frontApp : FRONT_APP_PLACEHOLDER;
}

export function formatConsoleWindowTitle(
  baseTitle: string,
  frontApp: string | null | undefined,
  running: boolean,
): string {
  if (!running || !frontApp || frontApp.trim().length === 0) return baseTitle;
  return `${baseTitle} — ${frontApp}`;
}

export function applyTextIfChanged(
  el: { textContent: string | null } | null | undefined,
  nextText: string,
): boolean {
  if (!el || el.textContent === nextText) return false;
  el.textContent = nextText;
  return true;
}
