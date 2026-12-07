/**
 * This Mac's standalone Settings window (`configuration-<id>`).
 *
 * Pure, like `sections.ts` and `hardware-pages.ts`: takes a context and returns HTML, reads no
 * module state, and has no path back into the window that renders it, so running/stopped layouts
 * and notes can be tested directly under Vitest.
 */
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { workspaceIcon } from "../shared/workspace-icons.ts";
import {
  availabilityNote,
  sectionToShow,
  type SectionKey,
} from "./live-while-running.ts";

export interface MacSettingsPanelContext {
  /** The sections this user can reach, as `[key, label, glyph, group]`. */
  sections: ReadonlyArray<readonly [string, string, string, string]>;
  /** The section last chosen. Falls back cleanly if absent (e.g. expert mode off). */
  chosen: string;
  /** The section body, rendered by `hardware-pages.ts`. */
  content: (section: string) => string;
  /** Profile facts for navigation, never a claim about live device state. */
  summary?: (section: string) => string;
}

export function renderMacSettingsPanel(
  isRunning: boolean,
  context: MacSettingsPanelContext,
): string {
  const keys = context.sections.map(([key]) => key as SectionKey);
  const current = sectionToShow(context.chosen, keys) ?? context.chosen;
  const label = (key: string) => context.sections.find(([k]) => k === key)?.[1] || key;
  const body = context.content(current);
  // The concrete editor knows which controls are locked. Reusing its specific
  // explanation avoids stacking a generic shutdown note above the same warning.
  const hasLockNote = /class="[^"]*\bconfiguration-lock-note\b/.test(body);
  const note = isRunning && !hasLockNote
    ? availabilityNote(current as SectionKey) : null;

  return `
    <div class="console-settings__shell">
      <div class="console-settings__workspace">
        <nav class="console-settings__nav" aria-label="Settings sections">
          <span class="console-settings__nav-heading"><span>Setting</span><span>Value</span></span>
          ${keys.map((key) => `
            <button class="console-settings__tab ${key === current ? "active" : ""} ${key === "storage" ? "console-settings__tab--support" : ""}"
                    data-action="switch-section" data-section="${escapeAttr(key)}"
                    aria-current="${key === current ? "page" : "false"}">
              <span class="settings-item-icon" aria-hidden="true">${workspaceIcon(key)}</span>
              <span class="settings-item-label">${escapeHtml(label(key))}</span>
              <small>${escapeHtml(context.summary?.(key) || "")}</small>
            </button>
          `).join("")}
        </nav>
        <div class="console-settings__pane" data-settings-section="${escapeAttr(current)}">
        <div class="console-settings__section-heading"><h2>${escapeHtml(label(current))}</h2></div>
        ${note ? `<p class="console-settings__note">${escapeHtml(note)}</p>` : ""}
        <div class="console-settings__body configuration-content configuration-content--${escapeAttr(current)}"
             role="region" aria-label="${escapeAttr(label(current))} settings">
          ${body}
        </div>
        </div>
      </div>
    </div>`;
}
