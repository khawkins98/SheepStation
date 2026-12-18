import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { formatCacheSize } from "./app-settings.ts";

export interface UnclassicRuntimeStatus {
  available: boolean;
  managedInstalled: boolean;
  installerAvailable: boolean;
  version: string;
  license: string;
  licenseUrl: string;
  sourceUrl: string;
  installerBytes: number;
  path?: string | null;
  backendKrunAvailable?: boolean;
  activeUnclassicMac?: boolean;
}

export interface UnclassicInstallProgress {
  phase: "downloading" | "verifying" | "extracting";
  downloadedBytes: number;
  totalBytes: number;
}

export const unclassicActions = ["status", "install", "remove"] as const;
type Action = typeof unclassicActions[number];
export interface UnclassicView {
  status: UnclassicRuntimeStatus | null;
  pending: "install" | "remove" | null;
  error: string | null;
  progress?: UnclassicInstallProgress | null;
}

/** One controller per Settings window. */
export function unclassicSettings(
  request: (action: Action) => Promise<UnclassicRuntimeStatus | null>,
  render: () => void,
) {
  const view: UnclassicView = { status: null, pending: null, error: null };
  let revision = 0;

  async function run(action: Action = "status"): Promise<void> {
    if (view.pending) return;
    // A click can overtake a focus refresh. Ignore stale reads even if they complete last.
    const current = ++revision;
    const before = JSON.stringify(view);
    if (action !== "status") {
      view.pending = action;
      view.error = null;
      delete view.progress;
      render();
    }
    try {
      const status = await request(action);
      if (current !== revision) return;
      view.status = status;
      view.error = null;
    } catch (error) {
      if (current !== revision) return;
      view.error = typeof error === "string"
        ? error
        : error instanceof Error && error.message
          ? error.message
          : "Could not reach UnClassic runtime service. Try again.";
    }
    view.pending = null;
    delete view.progress;
    if (action !== "status" || before !== JSON.stringify(view)) render();
  }

  function setProgress(progress: UnclassicInstallProgress | null): void {
    if (progress === null) {
      if (view.progress !== undefined) {
        delete view.progress;
        render();
      }
      return;
    }
    if (view.pending !== "install") return;
    view.progress = progress;
    render();
  }

  return { view, run, setProgress };
}

function runtimeLocation(path: string): string {
  const parts = path.split("/");
  if (path.length <= 44 || parts.length <= 4) return path;
  return "…/" + parts.slice(-3).join("/");
}

function safeHttpsLink(url: string, label: string): string {
  const trimmed = url.trim();
  if (!trimmed.startsWith("https://")) return "";
  return `<a href="${escapeAttr(trimmed)}" target="_blank" rel="noopener noreferrer">${escapeHtml(label)}</a>`;
}

export function renderUnclassic(view: UnclassicView): string {
  const { status, pending, error } = view;
  if (!status && !error) return "";
  if (status && !status.available && !status.installerAvailable && !status.version && !error) {
    return "";
  }

  const installed = Boolean(status?.available);
  const managedInstalled = Boolean(status?.managedInstalled);
  const installerAvailable = Boolean(status?.installerAvailable);
  const activeMac = Boolean(status?.activeUnclassicMac);
  const primaryDisabled = Boolean(pending || activeMac);
  const version = (status?.version || "").trim();
  const sizeText = status?.installerBytes && status.installerBytes > 0
    ? formatCacheSize(status.installerBytes)
    : "";
  const badge = error
    ? "Unavailable"
    : pending === "install"
      ? "Installing…"
      : pending === "remove"
        ? "Removing…"
        : installed
          ? "Installed"
          : "Not installed";

  const detailParts: string[] = [];
  if (version) detailParts.push(`v${version}`);
  if (sizeText && !installed) detailParts.push(`${sizeText} download`);
  if (status?.backendKrunAvailable) detailParts.push("libkrun 3D backend staged");

  const links = [
    safeHttpsLink(status?.licenseUrl || "", status?.license ? `${status.license} License` : "GPLv2 License"),
    safeHttpsLink(status?.sourceUrl || "", "Runtime Source"),
  ].filter(Boolean);

  const primaryAction = !installed && installerAvailable
    ? `<button type="button" class="btn btn-primary btn-sm" id="unclassic-primary"
         data-action="unclassic" data-unclassic="install"
         ${primaryDisabled ? 'aria-disabled="true" disabled' : ""}>${pending === "install" ? "Installing Linux Runtime…" : "Install Linux Runtime"}</button>`
    : "";
  const removeAction = managedInstalled
    ? `<button type="button" class="btn btn-secondary btn-sm" id="${primaryAction ? "unclassic-remove" : "unclassic-primary"}"
         data-action="unclassic" data-unclassic="remove"
         ${primaryDisabled ? 'aria-disabled="true" disabled' : ""}>${pending === "remove" ? "Removing…" : "Remove Linux Runtime…"}</button>`
    : "";
  const checkAction = error
    ? `<button type="button" class="btn btn-secondary btn-sm" id="${!primaryAction && !removeAction ? "unclassic-primary" : "unclassic-status"}"
         data-action="unclassic" data-unclassic="status"
         ${pending ? 'aria-disabled="true"' : ""}>Check Again</button>`
    : "";

  const unpinnedNote = !installed && !installerAvailable && !error
    ? `<p class="ss-text-muted">No prebuilt Linux runtime archive is pinned in this build yet.</p>`
    : "";

  const progress = pending === "install" ? view.progress ?? null : null;
  const pct = progress?.phase === "downloading" && progress.totalBytes > 0
    ? Math.min(100, Math.max(0, Math.round((progress.downloadedBytes / progress.totalBytes) * 100)))
    : null;
  const progressBar = pending === "install"
    ? pct !== null
      ? `<progress class="unclassic-progress" max="100" value="${pct}" aria-label="UnClassic Linux Runtime install progress"></progress>`
      : `<progress class="unclassic-progress" aria-label="UnClassic Linux Runtime install progress"></progress>`
    : "";
  const statusNote = pending === "install"
    ? progress?.phase === "verifying"
      ? "Verifying SHA-256 checksum…"
      : progress?.phase === "extracting"
        ? "Extracting Linux runtime…"
        : progress?.phase === "downloading" && progress.totalBytes > 0
          ? `Downloading Linux runtime… ${formatCacheSize(progress.downloadedBytes)} of ${formatCacheSize(progress.totalBytes)} (${pct}%)`
          : "Downloading and verifying the Linux runtime archive…"
    : pending === "remove"
      ? "Removing the Linux runtime…"
      : activeMac && installed
        ? "Shut down running UnClassic Macs before removing the Linux runtime."
        : installed
          ? "Downloaded and verified with SHA-256. Individual apps can be added on demand from Software Center inside Mac OS 9."
          : "Optional third-party GPLv2 runtime downloaded on demand and verified with SHA-256.";

  return `
    <section class="overview-section unclassic" aria-labelledby="app-settings-unclassic">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-unclassic">UnClassic Linux Runtime</h3>
          <p>Run Debian 13 ARM64 apps (Firefox, Geany, and Software Center Flatpak apps) in Mac OS 9.2.2 windows. Linux starts lazily on demand and stops automatically when idle.</p>
        </div>
        <span class="managed-badge">${badge}</span>
      </div>
      ${status?.path ? `<div class="file-input">
        <span class="form-label">Location</span>
        <span class="file-path" title="${escapeAttr(status.path)}">${escapeHtml(runtimeLocation(status.path))}</span>
      </div>` : ""}
      ${detailParts.length > 0 || links.length > 0 ? `<p class="ss-text-muted">
        ${escapeHtml(detailParts.join(" · "))}${detailParts.length > 0 && links.length > 0 ? " · " : ""}${links.join(" · ")}
      </p>` : ""}
      <p class="ss-text-muted">Removal or replacement keeps the old Linux disk in an UnClassic Recovery folder beside the runtime location. A new install starts fresh. Delete the recovery folder only when you no longer need its files.</p>
      ${error ? `<div class="setup-callout error" role="alert">${escapeHtml(error)}</div>` : ""}
      ${unpinnedNote}
      ${(primaryAction || removeAction || checkAction) ? `<div class="file-input">
        ${primaryAction}
        ${removeAction}
        ${checkAction}
      </div>` : ""}
      ${progressBar}
      <p class="ss-text-muted" role="status">${statusNote}</p>
    </section>
  `;
}
