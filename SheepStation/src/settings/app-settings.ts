/**
 * App Settings — everything about SheepStation itself, rather than about one Mac.
 *
 * This window exists because two genuinely app-global things had no home. Expert mode lived
 * inside one Mac's Configuration window while applying to every Mac, and the emulator engine
 * path was reachable ONLY from an error banner -- so it could not be inspected or changed
 * while the app was working. Meanwhile Cmd-comma, the macOS shortcut for app settings, opened
 * a per-Mac document window.
 *
 * Pure rendering, like `sections.ts`: it takes a context and returns HTML, reads no module
 * state of its own, and has no path back into the window that renders it.
 *
 * See the IA spec, section 3.1.
 */
import { renderUnclassic, type UnclassicView } from "./unclassic.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { engineWarning, QUARANTINE_EXPLANATION } from "../shared/engine-warning.ts";

export interface EmulatorEngineStatus {
  found: boolean;
  path: string;
  detail: string;
  /** Which rule chose the engine (#2529): `bundled`, `chosen`, `environment` or `discovered`. */
  source?: string;
  /** Whether this app carries its own engine, so a chosen override can be undone. */
  bundledAvailable?: boolean;
  /** Whether the engine carries the NewSheep marker (#2529). */
  identified?: boolean;
  /** Plain-language warning when it does not. Shown, never enforced. */
  warning?: string | null;
}

export interface StagedCacheStatus {
  path: string;
  exists: boolean;
  entries: number;
  bytes: number;
  /** Entries a Mac currently has in its drive. Clearing must not touch these. */
  inUse: number;
}

export interface AppSettingsContext {
  unclassic: UnclassicView;
  engine: EmulatorEngineStatus | null;
  /** Null until the first read answers. */
  library: { path: string; exists: boolean } | null;
  expertMode: boolean;
  quarantineDetected: boolean;
  /** Null until the first read answers. */
  stagedCache: StagedCacheStatus | null;
  clearingCache: boolean;
}

/** Bytes as something a person reads, rounded the way a disk size is usually quoted. */
export function formatCacheSize(bytes: number): string {
  if (bytes < 1024) return `${bytes} bytes`;
  const units = ["KiB", "MiB", "GiB", "TiB"];
  let value = bytes / 1024;
  let unit = 0;
  while (value >= 1024 && unit < units.length - 1) {
    value /= 1024;
    unit += 1;
  }
  return `${value >= 10 ? Math.round(value) : value.toFixed(1)} ${units[unit]}`;
}

export function renderAppSettings(context: AppSettingsContext): string {
  return `
    <div class="configuration-shell app-settings-shell">
      <header class="configuration-header">
        <div class="configuration-header__identity">
          <span class="configuration-header__eyebrow">SheepStation</span>
          <div class="configuration-header__title-row"><h1>SheepStation Settings</h1></div>
          <p>These apply to SheepStation itself, and to every Mac. Changes save automatically.</p>
        </div>
      </header>
      <div class="settings-body app-settings-body">
        <main class="settings-content">
          ${renderUnclassic(context.unclassic)}
          ${renderEngineGroup(context)}
          ${renderExpertGroup(context)}
          ${renderLibraryGroup(context)}
          ${renderStagedCacheGroup(context)}
        </main>
      </div>
    </div>`;
}

/** The badge beside the engine path: whether it is usable, and whether it is the built-in one. */
export function engineBadge(engine: EmulatorEngineStatus | null): string {
  if (!engine?.found) return "Missing";
  // An unidentified engine is still usable (#2529 warns, never refuses), so it is not
  // "Missing"; but "Ready" would contradict the warning printed right under it.
  if (engineWarning(engine)) return "Unverified";
  return engine.source === "bundled" ? "Built in" : "Ready";
}

/**
 * Offer to return to the built-in engine only when there is one and the user's own choice is
 * what replaced it (#2529). Not under `$NS_SLOT_BINARY`: the environment would still win, so the
 * button would appear to do nothing; and not when nothing is bundled, because forgetting the
 * choice could then leave the app with no engine at all.
 */
export function offersBuiltInEngine(engine: EmulatorEngineStatus | null): boolean {
  return Boolean(engine?.found && engine.bundledAvailable && engine.source === "chosen");
}

function renderEngineGroup(context: AppSettingsContext): string {
  const engine = context.engine;
  const found = engine?.found ?? false;
  const intro = engine?.bundledAvailable
    ? `SheepShaver is what actually runs a Mac, and SheepStation includes it. Choose a different
             build only if you work on the emulator itself.`
    : `SheepShaver is what actually runs a Mac. SheepStation finds it for you; choose it
             yourself if it lives somewhere unusual.`;
  return `
    <section class="overview-section" aria-labelledby="app-settings-engine">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-engine">Emulator engine</h3>
          <p>${intro}</p>
        </div>
      </div>
      <div class="form-group">
        <span class="form-label">SheepShaver</span>
        <div class="file-input">
          <span class="file-path" title="${escapeAttr(engine?.path || "")}">${
            engine === null
              ? "Checking…"
              : found
                ? escapeHtml(engine.path)
                : "Not found"
          }</span>
          <span class="managed-badge">${engineBadge(engine)}</span>
        </div>
        <p class="ss-text-muted">${engine ? escapeHtml(engine.detail) : "Looking for the emulator…"}</p>
        ${engineWarning(engine)
          ? `<div class="setup-callout error" role="status" data-engine-warning>${escapeHtml(engineWarning(engine) ?? "")}</div>`
          : ""}
        <div style="display: flex; gap: 8px; margin-top: 8px;">
          <button class="btn btn-secondary btn-sm" data-action="choose-emulator">Choose SheepShaver…</button>
          ${offersBuiltInEngine(engine)
            ? '<button class="btn btn-secondary btn-sm" data-action="use-bundled-emulator">Use Built-in Engine</button>'
            : ""}
          ${context.quarantineDetected
            ? '<button class="btn btn-secondary btn-sm" data-action="clear-quarantine">Clear Quarantine</button>'
            : ""}
        </div>
        ${context.quarantineDetected
          ? `<p class="ss-text-muted">${escapeHtml(QUARANTINE_EXPLANATION)}</p>`
          : ""}
      </div>
    </section>`;
}

function renderExpertGroup(context: AppSettingsContext): string {
  return `
    <section class="overview-section" aria-labelledby="app-settings-expert">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-expert">Expert mode</h3>
          <p>For working on the emulator itself.</p>
        </div>
      </div>
      <div class="form-group">
        <label for="app-setting-expert-mode">Expert mode</label>
        <select class="input" id="app-setting-expert-mode">
          <option value="off" ${context.expertMode ? "" : "selected"}>Off (recommended)</option>
          <option value="on" ${context.expertMode ? "selected" : ""}>On</option>
        </select>
        <p class="ss-text-muted">Reveals the Diagnostics section, the JIT cache and expert
           emulator settings, the Inspector in each Mac's Actions menu, and Host Runs… in the
           Mac List. These exist for working on the emulator itself and
           <strong>cannot repair a Mac that will not start</strong>. Applies to every Mac.</p>
      </div>
    </section>`;
}

function renderLibraryGroup(context: AppSettingsContext): string {
  const library = context.library;
  return `
    <section class="overview-section" aria-labelledby="app-settings-library">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-library">Where your Macs are kept</h3>
          <p>Each Mac is a folder holding its disks, settings and logs.</p>
        </div>
      </div>
      <div class="form-group">
        <div class="file-input">
          <span class="file-path" title="${escapeAttr(library?.path || "")}">${
            library === null ? "Checking…" : escapeHtml(library.path)
          }</span>
          <button class="btn btn-secondary btn-sm" data-action="reveal-library" ${
            library?.exists ? "" : "disabled"
          }>Show in Finder</button>
        </div>
        <p class="ss-text-muted">${
          library && !library.exists
            ? "This folder does not exist yet. It is created with your first Mac."
            : "To reach just one Mac's folder, use Show Files in its Actions menu."
        }</p>
      </div>
    </section>`;
}

/**
 * Downloaded and prepared software, kept so the same title is not built twice.
 *
 * It had no interface of any kind -- no way to see it, no way to clear it, and no eviction --
 * and reached 12 GB on a maintainer's machine before anyone looked (#1007). Showing the number
 * is most of the fix: a cache nobody can see is one nobody can reason about.
 *
 * Clearing deliberately keeps anything a Mac currently has in its drive. A staged image is not
 * merely a download; `runtime_optical_media` points straight into this directory, so deleting
 * one out from under a Mac would surface later as a broken disc rather than as anything to do
 * with a cache.
 */
function renderStagedCacheGroup(context: AppSettingsContext): string {
  const cache = context.stagedCache;
  const canClear = Boolean(cache && cache.entries > cache.inUse) && !context.clearingCache;
  return `
    <section class="overview-section" aria-labelledby="app-settings-cache">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-cache">Downloaded software</h3>
          <p>Titles are kept after they are prepared, so the same one is not built twice.</p>
        </div>
      </div>
      <div class="form-group">
        <div class="file-input">
          <span class="file-path">${cache === null
            ? "Checking…"
            : cache.entries === 0
              ? "Nothing kept yet"
              : `${cache.entries} item${cache.entries === 1 ? "" : "s"} · ${escapeHtml(formatCacheSize(cache.bytes))}`}</span>
          <button class="btn btn-secondary btn-sm" data-action="reveal-staged-cache" ${
            cache?.exists ? "" : "disabled"
          }>Show in Finder</button>
          <button class="btn btn-secondary btn-sm" data-action="clear-staged-cache" ${
            canClear ? "" : "disabled"
          }>${context.clearingCache ? "Clearing…" : "Empty…"}</button>
        </div>
        <p class="ss-text-muted">${cache && cache.inUse > 0
          ? `${cache.inUse} of these ${cache.inUse === 1 ? "is" : "are"} in a Mac's drive right now and ${cache.inUse === 1 ? "is" : "are"} kept when you empty this.`
          : "Emptying this frees the space. Anything you use again is downloaded and prepared again."}</p>
      </div>
    </section>`;
}
