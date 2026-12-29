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

/**
 * Helpers that run without a menu bar, so they can never be the app a person is using.
 *
 * WHY: the engine samples CurApName, which names whichever process has the CPU at that instant. On
 * an idle 9.2.2 desktop that alternates between Finder and Control Strip Extension about twice a
 * second, so the panel and the window title flickered to the helper. Names only: an unlisted
 * helper can still show.
 */
const BACKGROUND_ONLY_APPS = new Set(["AirPort AP", "Control Strip Extension", "SheepStation Agent"]);

/** The app to show for this sample: a background helper's turn keeps the previous answer. */
export function settledFrontApp(sampled: string | null, previous: string | null): string | null {
  return sampled !== null && BACKGROUND_ONLY_APPS.has(sampled) ? previous : sampled;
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
