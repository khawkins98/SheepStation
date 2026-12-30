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
import type {
  HostWebViewSettingsView,
  HybridPolicyView,
  McpAuditEntry,
  McpEndpointInfo,
  McpPairedClientView,
} from "../shared/ipc-types.ts";
import { formatDigestShort } from "../shared/hybrid-approval-ui.ts";
import { MCP_CONSENT_CAPABILITY_LABELS } from "../shared/mcp-consent.ts";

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

export interface AppMcpSettingsView {
  status: McpEndpointInfo | null;
  clients: McpPairedClientView[];
  audit: McpAuditEntry[];
  filterClient: string;
  filterVm: string;
  vms: Array<{ id: string; name: string }>;
}

export interface AppHostWebViewSettingsView {
  settings: HostWebViewSettingsView | null;
  error: string | null;
  busy?: boolean;
  statusMessage?: string | null;
  statusKind?: "success" | "error" | null;
  profileDraft?: string | null;
}

export interface AppHybridSettingsView {
  policy: HybridPolicyView | null;
  error: string | null;
  busy?: boolean;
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
  mcp?: AppMcpSettingsView;
  hostWebView?: AppHostWebViewSettingsView;
  hybrid?: AppHybridSettingsView;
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
          ${renderMcpAutomationGroup(context)}
          ${renderHostWebViewGroup(context)}
          ${renderHybridApplicationsGroup(context)}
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

function renderMcpAutomationGroup(context: AppSettingsContext): string {
  const mcp = context.mcp;
  if (!mcp) return "";
  const status = mcp.status;
  const badge = status?.listening
    ? "Listening"
    : status?.enabled
      ? "Starting…"
      : "Off";
  const clientOptions = mcp.clients
    .map((c) => `<option value="${escapeAttr(c.clientId)}" ${mcp.filterClient === c.clientId ? "selected" : ""}>${escapeHtml(c.name)}</option>`)
    .join("");
  const vmOptions = mcp.vms
    .map((v) => `<option value="${escapeAttr(v.id)}" ${mcp.filterVm === v.id ? "selected" : ""}>${escapeHtml(v.name)}</option>`)
    .join("");
  const clientsHtml = mcp.clients.length === 0
    ? '<p class="ss-text-muted">No MCP clients paired yet. Pair a client to issue a private token.</p>'
    : `<ul class="mcp-client-list" aria-label="Paired MCP clients">${mcp.clients.map((client) => {
        const grantsHtml = client.grants.length === 0
          ? '<span class="ss-text-muted">No permissions</span>'
          : client.grants.map((g) => g.capabilities.map((cap) => {
            const label = MCP_CONSENT_CAPABILITY_LABELS[cap] ?? cap;
            return `
              <span class="mcp-grant-chip">
                <span>${escapeHtml(g.vmName)}: ${escapeHtml(label)}${g.sessionOnly ? " (until the Mac stops)" : ""}</span>
                <button type="button"
                        class="btn-link mcp-grant-chip__revoke"
                        title="Revoke"
                        aria-label="Revoke permission for ${escapeAttr(client.name)} on ${escapeAttr(g.vmName)}: ${escapeAttr(label)}"
                        data-action="mcp-revoke-grant"
                        data-client-id="${escapeAttr(client.clientId)}"
                        data-vm-id="${escapeAttr(g.vmId)}"
                        data-capability="${escapeAttr(cap)}">×</button>
              </span>`;
          }).join("")).join("");
        return `
          <li class="mcp-client-row">
            <div class="mcp-client-row__top">
              <div>
                <strong>${escapeHtml(client.name)}</strong>
                <span class="ss-text-muted">Token prefix: <code>${escapeHtml(client.tokenPrefix)}…</code></span>
                <div class="ss-text-muted">Paired: ${escapeHtml(client.createdAtUtc)}${client.lastUsedAtUtc ? ` · Last used: ${escapeHtml(client.lastUsedAtUtc)}` : ""}</div>
              </div>
              <div class="mcp-client-row__actions">
                <button type="button" class="btn btn-secondary btn-sm" data-action="mcp-rotate-token" data-client-id="${escapeAttr(client.clientId)}">Rotate Token…</button>
                <button type="button" class="btn btn-danger btn-sm" data-action="mcp-revoke-client" data-client-id="${escapeAttr(client.clientId)}">Revoke</button>
              </div>
            </div>
            <div class="mcp-client-row__grants">${grantsHtml}</div>
          </li>`;
      }).join("")}</ul>`;

  const auditRows = mcp.audit.length === 0
    ? '<p class="ss-text-muted">No recorded MCP activity yet.</p>'
    : `<div class="mcp-audit-scroll" role="region" aria-label="MCP audit log entries" tabindex="0">
        <table class="mcp-audit-table">
          <thead>
            <tr>
              <th scope="col">Time (UTC)</th>
              <th scope="col">Client</th>
              <th scope="col">Mac</th>
              <th scope="col">Tool</th>
              <th scope="col">Outcome</th>
            </tr>
          </thead>
          <tbody>
            ${mcp.audit.map((row) => `
              <tr>
                <td>${escapeHtml(row.timestampUtc)}</td>
                <td>${escapeHtml(row.clientName)}</td>
                <td>${escapeHtml(row.vmName)}</td>
                <td><code>${escapeHtml(row.tool)}</code> <span class="ss-text-muted">(${escapeHtml(row.tier)})</span></td>
                <td>${escapeHtml(row.outcome)}${row.reason ? ` (${escapeHtml(row.reason)})` : ""}</td>
              </tr>`).join("")}
          </tbody>
        </table>
      </div>`;

  return `
    <section class="overview-section" aria-labelledby="app-settings-mcp">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-mcp">Automation (MCP)</h3>
          <p>Off by default per Mac. Paired local clients connect over a private user-only Unix socket via <code>mcp-stdio-bridge</code>.</p>
        </div>
        <span class="managed-badge" data-mcp-listener-badge>${badge}</span>
      </div>
      <div class="form-group">
        <span class="form-label">Socket endpoint</span>
        <div class="file-input">
          <span class="file-path" title="${escapeAttr(status?.socketPath || "")}">${
            status === null
              ? "Checking…"
              : status.listening
                ? escapeHtml(status.socketPath)
                : "Inactive (enable Automation (MCP) in a Mac's Settings to start)"
          }</span>
        </div>
        ${status?.bridgeBinaryHint ? `<p class="ss-text-muted">Bridge command: <code>${escapeHtml(status.bridgeBinaryHint)}</code></p>` : ""}
      </div>
      <div class="form-group">
        <div class="mcp-section-bar">
          <span class="form-label">Paired clients</span>
          <div class="mcp-section-bar__actions">
            <button type="button" class="btn btn-primary btn-sm" data-action="mcp-pair-client">Pair New Client…</button>
            ${mcp.clients.length > 0 ? '<button type="button" class="btn btn-danger btn-sm" data-action="mcp-revoke-all">Revoke All Clients…</button>' : ""}
          </div>
        </div>
        ${clientsHtml}
      </div>
      <div class="form-group">
        <div class="mcp-section-bar">
          <span class="form-label">Audit log</span>
          <div class="mcp-section-bar__actions">
            <select class="input input-sm" id="mcp-audit-filter-client" aria-label="Filter audit log by client">
              <option value="">All clients</option>
              ${clientOptions}
            </select>
            <select class="input input-sm" id="mcp-audit-filter-vm" aria-label="Filter audit log by Mac">
              <option value="">All Macs</option>
              ${vmOptions}
            </select>
            <button type="button" class="btn btn-secondary btn-sm" data-action="mcp-refresh-audit">Refresh</button>
            <button type="button" class="btn btn-secondary btn-sm" data-action="mcp-export-audit">Export as Text…</button>
            <button type="button" class="btn btn-secondary btn-sm" data-action="mcp-clear-audit">Clear Log…</button>
          </div>
        </div>
        ${auditRows}
      </div>
    </section>`;
}

/**
 * Validate a Host Web Service profile ID, matching the Rust and C++ rules:
 * 1 to 64 ASCII [A-Za-z0-9._-], and neither "." nor "..".
 */
export function validateHostWebViewProfileId(id: string): string | null {
  if (id.length === 0 || id.length > 64) {
    return "Profile ID must be 1 to 64 ASCII characters (A-Z, a-z, 0-9, ., _, -).";
  }
  if (id === "." || id === "..") {
    return 'Profile ID must not be "." or "..".';
  }
  if (!/^[A-Za-z0-9._-]+$/.test(id)) {
    return "Profile ID may contain only ASCII letters, digits, '.', '_', or '-'.";
  }
  return null;
}

function renderHostWebViewGroup(context: AppSettingsContext): string {
  const hostWebView = context.hostWebView;
  if (!hostWebView) return "";
  const settings = hostWebView.settings;
  const busy = Boolean(hostWebView.busy);
  const badge = hostWebView.error
    ? "Error"
    : settings === null
      ? "Checking…"
      : settings.enabled
        ? "Enabled"
        : "Disabled";
  const helperBadge = settings === null
    ? "Checking…"
    : settings.helperFound
      ? "Ready"
      : "Missing";
  const profileId = settings?.profileId ?? null;
  const isPersistent = profileId !== null && profileId.length > 0;
  const profileInputValue = hostWebView.profileDraft ?? profileId ?? "";
  const controlsDisabled = settings === null || busy;
  const canClear = Boolean(settings && settings.helperFound && isPersistent && !busy);
  const errorHtml = hostWebView.error
    ? `<p class="ss-text-error" role="alert">Could not read Host Web Service settings: ${escapeHtml(hostWebView.error)}</p>`
    : "";
  const statusHtml = hostWebView.statusMessage
    ? `<p class="${hostWebView.statusKind === "error" ? "ss-text-error" : "ss-text-muted"}" role="status" data-host-webview-status>${escapeHtml(hostWebView.statusMessage)}</p>`
    : "";
  const helperPathText = settings === null
    ? "Checking…"
    : settings.helperFound
      ? settings.helperPath || "Found"
      : "Not found (expected sheepstation-web-helper next to SheepShaver or via NS_WEBVIEW_HELPER_BIN)";

  return `
    <section class="overview-section" aria-labelledby="app-settings-host-webview">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-host-webview">Host Web Service</h3>
          <p>Host-trusted WebView helper for opt-in web rendering. Changes apply on the next Mac launch.</p>
        </div>
        <span class="managed-badge" data-host-webview-badge>${escapeHtml(badge)}</span>
      </div>
      ${errorHtml}
      ${statusHtml}
      <div class="form-group">
        <div class="mcp-section-bar">
          <label for="host-webview-enabled">
            <input type="checkbox"
                   id="host-webview-enabled"
                   ${settings?.enabled ? "checked" : ""}
                   ${controlsDisabled ? "disabled" : ""}>
            Enable Host Web Service
          </label>
          <div class="mcp-section-bar__actions">
            <button type="button" class="btn btn-secondary btn-sm" data-action="host-webview-refresh" ${busy ? "disabled" : ""}>Refresh</button>
          </div>
        </div>
        <p class="ss-text-muted">Off by default. Enables the opt-in SHEEP-WEBVIEW bridge over a separate host helper process.</p>
      </div>
      <div class="form-group">
        <label for="host-webview-profile-mode">Browser data</label>
        <select class="input" id="host-webview-profile-mode" ${controlsDisabled ? "disabled" : ""}>
          <option value="ephemeral" ${isPersistent ? "" : "selected"}>Ephemeral (forget on quit)</option>
          <option value="persistent" ${isPersistent ? "selected" : ""}>Persistent profile</option>
        </select>
        <p class="ss-text-muted">${
          isPersistent
            ? "Cookies and site storage are saved under this profile ID across launches."
            : "All cookies, cache, and website data are discarded when the helper quits."
        }</p>
      </div>
      ${isPersistent
        ? `<div class="form-group">
            <label for="host-webview-profile-id">Profile ID</label>
            <div class="mcp-section-bar">
              <input type="text"
                     class="input"
                     id="host-webview-profile-id"
                     value="${escapeAttr(profileInputValue)}"
                     maxlength="64"
                     pattern="[A-Za-z0-9._-]+"
                     autocomplete="off"
                     spellcheck="false"
                     ${controlsDisabled ? "disabled" : ""}>
              <button type="button"
                      class="btn btn-secondary btn-sm"
                      data-action="host-webview-save-profile"
                      ${controlsDisabled ? "disabled" : ""}>Save Profile ID</button>
            </div>
            <p class="ss-text-muted">1 to 64 ASCII characters (A-Z, a-z, 0-9, ., _, -); not "." or "..".</p>
          </div>`
        : ""}
      <div class="form-group">
        <span class="form-label">WebView helper</span>
        <div class="file-input">
          <span class="file-path" title="${escapeAttr(settings?.helperPath || "")}">${escapeHtml(helperPathText)}</span>
          <span class="managed-badge" data-host-webview-helper-badge>${escapeHtml(helperBadge)}</span>
        </div>
        <div style="display: flex; gap: 8px; margin-top: 8px;">
          <button type="button"
                  class="btn btn-danger btn-sm"
                  data-action="host-webview-clear-profile"
                  ${canClear ? "" : "disabled"}>Clear Saved Browser Data</button>
        </div>
        <p class="ss-text-muted">${
          !isPersistent
            ? "Select a persistent profile to manage or clear saved browser data."
            : !settings?.helperFound
              ? "Install or configure sheepstation-web-helper to clear saved browser data."
              : "Deletes saved cookies, cache, and website data for the selected profile ID."
        }</p>
      </div>
    </section>`;
}

function renderHybridApplicationsGroup(context: AppSettingsContext): string {
  const hybrid = context.hybrid;
  if (!hybrid) return "";
  const policy = hybrid.policy;
  const busy = Boolean(hybrid.busy);
  const controlsDisabled = policy === null || busy;
  const badge = hybrid.error
    ? "Error"
    : policy === null
      ? "Checking..."
      : policy.killSwitchEffective
        ? "Kill Switch Active"
        : policy.hybridEnabled
          ? "Active"
          : "Disabled";

  const killSwitchOn = Boolean(policy?.killSwitchJson);
  const envOverrideHtml = policy?.killSwitchEnvActive
    ? '<p class="ss-text-muted"><strong>Environment override:</strong> <code>NS_HYBRID_KILL_SWITCH</code> is active and blocks all launches.</p>'
    : "";
  const errorHtml = hybrid.error
    ? `<p class="ss-text-error">Could not read hybrid approval store: ${escapeHtml(hybrid.error)}</p>`
    : "";

  const entriesHtml = !policy || policy.entries.length === 0
    ? '<p class="ss-text-muted">No approved, revoked, or pending Hybrid Applications recorded yet.</p>'
    : `<div class="mcp-audit-scroll" role="region" aria-label="Hybrid Application packages" tabindex="0">
        <table class="mcp-audit-table">
          <thead>
            <tr>
              <th scope="col">Package ID</th>
              <th scope="col">SHA-256 Digest</th>
              <th scope="col">Status</th>
              <th scope="col">Tier</th>
              <th scope="col">Limits</th>
              <th scope="col">Actions</th>
            </tr>
          </thead>
          <tbody>
            ${policy.entries.map((entry) => `
              <tr>
                <td><code>${escapeHtml(entry.packageId)}</code></td>
                <td title="${escapeAttr(entry.packageDigest)}"><code>${escapeHtml(formatDigestShort(entry.packageDigest))}</code></td>
                <td>${escapeHtml(entry.status)}</td>
                <td>${escapeHtml(entry.trustTier)}</td>
                <td>${escapeHtml(String(entry.maxMemMib))} MiB, ${escapeHtml(String(entry.maxTimeoutMs))} ms${entry.allowTiles ? ", tiles" : ""}</td>
                <td>
                  <div class="hybrid-row-actions">
                    ${entry.status !== "revoked"
                      ? `<button type="button" class="btn btn-secondary btn-sm" data-action="hybrid-revoke-entry" data-digest="${escapeAttr(entry.packageDigest)}">Revoke</button>`
                      : ""}
                    <button type="button" class="btn btn-danger btn-sm" data-action="hybrid-remove-entry" data-digest="${escapeAttr(entry.packageDigest)}">Remove</button>
                  </div>
                </td>
              </tr>`).join("")}
          </tbody>
        </table>
      </div>`;

  const trustedPubsHtml = !policy || policy.trustedPublishers.length === 0
    ? '<p class="ss-text-muted">No trusted publishers configured.</p>'
    : `<div class="mcp-audit-scroll" role="region" aria-label="Trusted Hybrid Application publishers" tabindex="0">
        <table class="mcp-audit-table">
          <thead>
            <tr>
              <th scope="col">Publisher ID</th>
              <th scope="col">Key SHA-256</th>
              <th scope="col">Tier</th>
              <th scope="col">Limits</th>
              <th scope="col">Actions</th>
            </tr>
          </thead>
          <tbody>
            ${policy.trustedPublishers.map((pub) => `
              <tr>
                <td><code>${escapeHtml(pub.publisherId)}</code></td>
                <td title="${escapeAttr(pub.pubkeySha256)}"><code>${escapeHtml(formatDigestShort(pub.pubkeySha256))}</code></td>
                <td>${escapeHtml(pub.trustTier)}</td>
                <td>${escapeHtml(String(pub.maxMemMib))} MiB, ${escapeHtml(String(pub.maxTimeoutMs))} ms${pub.allowTiles ? ", tiles" : ""}</td>
                <td>
                  <div class="hybrid-row-actions">
                    <button type="button" class="btn btn-danger btn-sm" data-action="hybrid-revoke-publisher" data-target="${escapeAttr(pub.pubkeySha256)}">Revoke Key</button>
                    <button type="button" class="btn btn-secondary btn-sm" data-action="hybrid-revoke-publisher" data-target="${escapeAttr(pub.publisherId)}">Revoke ID</button>
                  </div>
                </td>
              </tr>`).join("")}
          </tbody>
        </table>
      </div>`;

  const revokedPubsHtml = !policy || policy.revokedPublishers.length === 0
    ? '<p class="ss-text-muted">No revoked publishers or keys.</p>'
    : `<div class="mcp-audit-scroll" role="region" aria-label="Revoked Hybrid Application publishers" tabindex="0">
        <table class="mcp-audit-table">
          <thead>
            <tr>
              <th scope="col">Publisher ID or Key SHA-256</th>
              <th scope="col">Actions</th>
            </tr>
          </thead>
          <tbody>
            ${policy.revokedPublishers.map((target) => `
              <tr>
                <td title="${escapeAttr(target)}"><code>${escapeHtml(target.length === 64 ? formatDigestShort(target) : target)}</code></td>
                <td>
                  <button type="button" class="btn btn-secondary btn-sm" data-action="hybrid-unrevoke-publisher" data-target="${escapeAttr(target)}">Unrevoke</button>
                </td>
              </tr>`).join("")}
          </tbody>
        </table>
      </div>`;

  return `
    <section class="overview-section" aria-labelledby="app-settings-hybrid">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-hybrid">Hybrid Applications</h3>
          <p>Sandboxed compute only: no host file, clipboard, or network access. Approvals apply on the next launch without restarting.</p>
        </div>
        <span class="managed-badge" data-hybrid-policy-badge>${escapeHtml(badge)}</span>
      </div>
      ${errorHtml}
      <div class="form-group">
        <div class="mcp-section-bar">
          <label for="hybrid-enabled">
            <input type="checkbox"
                   id="hybrid-enabled"
                   ${policy?.hybridEnabled ? "checked" : ""}
                   ${controlsDisabled ? "disabled" : ""}>
            Enable Hybrid Applications
          </label>
          <div class="mcp-section-bar__actions">
            <button type="button" class="btn btn-secondary btn-sm" data-action="hybrid-refresh-policy" ${busy ? "disabled" : ""}>Refresh</button>
          </div>
        </div>
        <p class="ss-text-muted">Off by default. Changes apply on the next Mac launch.</p>
      </div>
      <div class="form-group">
        <div class="mcp-section-bar">
          <div>
            <span class="form-label">Kill-Switch</span>
            <p class="ss-text-muted">Blocks all new Hybrid Application launches immediately without rebuilding or restarting.</p>
            ${envOverrideHtml}
          </div>
          <div class="mcp-section-bar__actions">
            <button type="button"
                    class="btn ${killSwitchOn ? "btn-secondary" : "btn-danger"} btn-sm"
                    data-action="hybrid-toggle-kill-switch"
                    data-next-state="${killSwitchOn ? "off" : "on"}"
                    ${controlsDisabled ? "disabled" : ""}>
              ${killSwitchOn ? "Turn Off Kill-Switch" : "Turn On Kill-Switch"}
            </button>
          </div>
        </div>
      </div>
      <div class="form-group">
        <span class="form-label">Approved, Revoked, and Pending Packages</span>
        ${entriesHtml}
      </div>
      <div class="form-group">
        <span class="form-label">Trusted Publishers</span>
        ${trustedPubsHtml}
      </div>
      <div class="form-group">
        <span class="form-label">Revoked Publishers</span>
        ${revokedPubsHtml}
      </div>
    </section>`;
}
