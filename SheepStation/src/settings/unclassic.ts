import { escapeAttr, escapeHtml } from "../shared/escape.ts";

export interface UnclassicStatus {
  connection: "absent" | "disabled" | "enabled" | "unknown";
  /** True only when the host has staged an offline installer for a new workspace. */
  install?: boolean;
  /** Software Center preference for the next launch of an installed kit. */
  featured?: 0 | 1 | 2 | 3;
  /** True when the installed workspace includes the expanded Writer + 2048 set. */
  expanded?: boolean;
  ready: boolean;
  busy: boolean | null;
  path: string;
  problem: string | null;
}

export const unclassicActions = ["status", "setup", "enable", "disable", "open", "uninstall"] as const;
type Action = typeof unclassicActions[number];
export interface UnclassicView {
  status: UnclassicStatus | null;
  pending: Action | null;
  error: string | null;
}

/** One controller per Settings window. Only the backend knows how to locate or launch a workspace. */
export function unclassicSettings(
  request: (action: Action) => Promise<UnclassicStatus | null>,
  render: () => void,
) {
  const view: UnclassicView = { status: null, pending: null, error: null };
  let poll: ReturnType<typeof setTimeout> | undefined;
  let revision = 0;
  let openAfter = 0;

  async function run(action: Action = "status"): Promise<void> {
    // A redraw can reset click.detail mid-double-click while Open replaces Setup or Enable.
    if (view.pending || (action === "open" && performance.now() < openAfter)) return;
    clearTimeout(poll);
    // A click can overtake a focus refresh. Ignore that read even if it completes last.
    const current = ++revision;
    const before = JSON.stringify(view);
    if (action !== "status") {
      view.pending = action;
      view.error = null;
      render();
    }
    try {
      const status = await request(action);
      if (current !== revision) return;
      if (action === "setup" || action === "enable") openAfter = performance.now() + 500;
      view.status = status;
      view.error = null;
    } catch (error) {
      if (current !== revision) return;
      view.error = typeof error === "string" ? error : "Could not reach UnClassic. Try again.";
    }
    view.pending = null;
    // Leave the user's other controls alone during steady-state polling.
    if (action !== "status" || before !== JSON.stringify(view)) render();
    if (action === "open" && !view.error) await run();
    else if (view.status?.busy) poll = setTimeout(() => void run(), 2000);
  }

  return { view, run };
}

function workspaceGuide({ status, pending, error }: UnclassicView): string {
  if (pending === "setup") {
    return status?.install ? "Checking the installation files and preparing your disk…" : "Connecting workspace…";
  }
  if (pending === "open") return "Opening workspace…";
  if (error || !status?.ready) {
    return status?.busy
      ? "The workspace may be opening or in use. If the Mac is running, choose Special → Shut Down in Finder before recovery. Then choose Check Again."
      : "After resolving the problem, choose Check Again.";
  }
  const finder = "Look for Software Center and Terminal in the Linux Applications window. To reopen it, choose Gallery → Linux Applications in Finder.";
  if (status.busy) return `Workspace opening or in use. ${finder} Choose Special → Shut Down when finished.`;
  if (status.connection === "disabled") return "Enable UnClassic to open this workspace again.";
  if (status.connection === "enabled" && status.problem) return "Choose Open Workspace to try again.";
  const next = status.install ? "After installation, choose Open Workspace." :
    status.connection === "absent" ? "After connecting, choose Open Workspace." : "Choose Open Workspace.";
  return `${next} ${finder}`;
}

// Show the distinguishing project and workspace folders at narrow widths.
// Keep the full path in the tooltip even when its leading folders are hidden.
function workspaceLocation(path: string): string {
  const parts = path.split("/");
  if (path.length <= 42 || parts.length <= 4) return path;
  return "…/" + parts.slice(-3).join("/");
}

// Keep names local. The preferences are a bounded choice, never package
// text or an inventory of processes running in the current Mac.
export function nextLaunch(selection: UnclassicStatus["featured"], expanded?: boolean): string {
  const count = expanded ? 7 : 5;
  switch (selection) {
    case 0: return `${count} built-in apps only`;
    case 1: return `Firefox and ${count} built-in apps`;
    case 2: return `Calculator and ${count} built-in apps`;
    case 3: return `Firefox, Calculator and ${count} built-in apps`;
    default: return "";
  }
}

export function renderUnclassic(view: UnclassicView): string {
  const { status, pending, error } = view;
  if (!status && !error) return "";
  const connected = status?.connection === "enabled" || status?.connection === "disabled";
  const enabled = status?.connection === "enabled";
  const problem = error || status?.problem || (status && !status.ready ? "The workspace is unavailable." : null);
  const install = status?.install;
  const blocked = !!error || !status?.ready;
  const apps = blocked || install ? "" : nextLaunch(status?.featured, status?.expanded);
  const disconnectedBadge = install ? "Not installed" : "Not connected";
  const badge = blocked ? "Unavailable" : enabled ? "On" : connected ? "Off" : disconnectedBadge;
  // A previous launch warning persists until the next open. Readiness is authoritative.
  const available = !blocked && !(enabled && status.busy);
  const primary = !connected ? "setup" : enabled ? "open" : "enable";
  const connectLabel = install ? "Install UnClassic" : "Connect Workspace";
  const label = !connected ? connectLabel : enabled ? "Open Workspace" : "Enable";
  const setupDetail = install
    ? "Setup verifies local files and creates a private Mac startup disk. No download is needed."
    : "Connect to reuse the existing startup disk without reinstalling.";
  const detail = blocked ? "" : connected ? "Your other Macs stay unchanged." : setupDetail;

  // Keep the focused control in the tab order while the request is pending.
  function button(action: Action, text: string, main = false, available = true): string {
    return `<button class="btn btn-${main ? "primary" : "secondary"} btn-sm"
      id="unclassic-${main ? "primary" : action}" data-action="unclassic" data-unclassic="${action}"
      ${pending || !available ? 'aria-disabled="true"' : ""}>${text}</button>`;
  }

  return `
    <section class="overview-section unclassic" aria-labelledby="app-settings-unclassic">
      <div class="overview-section__heading">
        <div>
          <h3 id="app-settings-unclassic">UnClassic</h3>
          <p>Run offline Linux apps in a separate Mac OS 9 workspace. ${detail}</p>
        </div>
        <span class="managed-badge">${badge}</span>
      </div>
      ${status?.path ? `<div class="file-input">
        <span class="form-label">Workspace</span>
        <span class="file-path" title="${escapeAttr(status.path)}">${escapeHtml(workspaceLocation(status.path))}</span>
      </div>` : ""}
      ${problem ? `<div class="setup-callout error" role="alert">${escapeHtml(problem)}</div>` : ""}
      ${blocked && status?.path ? `<details class="ss-text-muted">
        <summary>Workspace location and recovery</summary>
        <p>Expected location</p>
        <code>${escapeHtml(status.path)}</code>
        <p>Keep the installation folder intact, including any disk and setup records.
          If setup stopped partway through, it cannot resume in an existing Workspace folder.</p>
      </details>` : ""}
      <div class="file-input">
        ${status && status.connection !== "unknown" ? button(primary, label, true, available) : ""}
        ${enabled ? button("disable", "Disable") : ""}
        ${connected ? button("uninstall", "Disconnect") : ""}
        ${blocked ? button("status", "Check Again") : ""}
      </div>
      ${apps ? `<p class="ss-text-muted"><strong>Next launch</strong> · ${apps}</p>` : ""}
      <p class="ss-text-muted" role="status">${workspaceGuide(view)}</p>
      <p class="ss-text-muted">Linux home and Gallery are temporary. Each boot starts with sharing off.
        To keep files, use <strong>Volume Sharing</strong> to share the startup disk and save there.
        All Linux apps can read and change
        the entire disk you share, including system files.</p>
      ${connected ? `<p class="ss-text-muted">Disable blocks new launches here. Disconnect removes the connection.
        Both keep your workspace, documents and any running session. Neither frees disk space.</p>` : ""}
    </section>`;
}
