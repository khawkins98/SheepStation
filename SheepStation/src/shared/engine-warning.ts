/**
 * The warning shown when the SheepShaver in use is not identifiable as a NewSheep build (#2529).
 *
 * The maintainer decision is to WARN, not refuse: a developer may point SheepStation at another
 * NewSheep build, including one from before the identifying marker existed. So nothing here
 * disables a control. It only makes sure the user hears about the likely cause before a boot
 * fails with a symptom instead.
 *
 * The backend decides (`engine_identity.rs`) and supplies the sentence; this module only places
 * it. Pure rendering, so it runs under vitest without a DOM or Tauri host.
 */
import { escapeHtml } from "./escape.ts";

export interface EngineWarningSource {
  found: boolean;
  /** Present only when the engine in use is not identifiable as NewSheep. */
  warning?: string | null;
  /** Which rule chose the engine: `bundled`, `chosen`, `environment` or `discovered`. */
  source?: string;
  bundledAvailable?: boolean;
}

/** The warning to show, or null when there is nothing to warn about. */
export function engineWarning(status: EngineWarningSource | null | undefined): string | null {
  if (!status?.found) return null;
  const text = status.warning?.trim();
  return text ? text : null;
}

/**
 * Plain-language explanation of a quarantined engine, shared by the Library banner and
 * SheepStation → Settings so the two never drift apart.
 *
 * "Gatekeeper quarantine detected on SheepShaver binary" named three mechanisms and no action.
 * This says what macOS did, what it means for the user, and what the button does. It does not say
 * the mark stops SheepShaver: on a clean Mac the built-in engine started with the mark in place
 * (rc.5, 2026-12-31). It promises nothing for an engine chosen from outside the app, which was not
 * tried. The button's
 * own label stays "Clear Quarantine": docs/RELEASE-CLEAN-MAC-TEST.md step 5 cites it.
 */
export const QUARANTINE_EXPLANATION =
  "macOS has marked SheepShaver as downloaded from the internet. The engine built into "
  + "SheepStation starts anyway. If macOS stops a Mac from starting, Clear Quarantine removes that "
  + "mark. Only do this for a copy you built yourself or downloaded on purpose.";

/** The Library banner shown when SheepShaver carries the quarantine flag. */
export function renderQuarantineBanner(): string {
  // role="status" so the warning is announced when it appears, like the engine warning above;
  // the inline colours are unchanged from the banner this replaced.
  return `<div class="error-banner" role="status" aria-label="Emulator engine quarantined" style="background: #f5a623; color: #000;">
      <span><span aria-hidden="true">⚠ </span>${escapeHtml(QUARANTINE_EXPLANATION)}</span>
      <button class="btn btn-sm" style="margin-left: 8px; background: #fff; color: #000; border: none; padding: 2px 10px; border-radius: 4px; cursor: pointer;" data-action="clear-quarantine">Clear Quarantine</button>
    </div>`;
}

/**
 * Library banner. Offers the two actions that resolve it: return to the built-in engine (only
 * when there is one and the user's own choice replaced it), or open Settings to choose again.
 */
export function renderEngineWarningBanner(status: EngineWarningSource | null | undefined): string {
  const text = engineWarning(status);
  if (!text) return "";
  const backToBuiltIn = status?.bundledAvailable && status.source === "chosen"
    ? '<button class="btn btn-secondary btn-sm" data-action="use-bundled-emulator">Use Built-in Engine</button>'
    : "";
  return `<div class="error-banner engine-warning" role="status" aria-label="Emulator engine warning">
      <span>${escapeHtml(text)}</span>
      <span class="error-banner__actions">
        ${backToBuiltIn}
        <button class="btn btn-secondary btn-sm" data-action="open-app-settings">Settings…</button>
      </span>
    </div>`;
}
