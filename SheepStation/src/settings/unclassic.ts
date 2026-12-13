import { escapeAttr, escapeHtml } from "../shared/escape.ts";

export interface UnclassicStatus {
  connection: "absent" | "disabled" | "enabled";
  /** True only when the host has staged an offline installer for a new workspace. */
  install?: boolean;
  ready: boolean;
  busy: boolean;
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
      view.error = typeof error === "string" ? error : "Could not reach Unclassic. Try again.";
    }
    view.pending = null;
    // Leave the user's other controls alone during steady-state polling.
    if (action !== "status" || before !== JSON.stringify(view)) render();
    if (action === "open" && !view.error) await run();
    else if (view.status?.busy) poll = setTimeout(() => void run(), 2000);
  }

  return { view, run };
}

export function renderUnclassic(view: UnclassicView): string {
  const { status, pending, error } = view;
  if (!status && !error) return "";
  const connected = status && status.connection !== "absent";
  const enabled = status?.connection === "enabled";
  const problem = error || status?.problem || (status && !status.ready ? "The workspace is unavailable." : null);
  const badge = enabled ? "On" : connected ? "Off" : "Not connected";
  // A previous launch warning persists until the next open. Readiness is authoritative.
  const available = !!status?.ready && !error && !(enabled && status.busy);
  const primary = !connected ? "setup" : enabled ? "open" : "enable";
  const setup = status?.install;
  const label = setup ? "Install Unclassic" : !connected ? "Set Up Unclassic" : enabled ? "Open Workspace" : "Enable";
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
          <h3 id="app-settings-unclassic">Unclassic</h3>
          <p>Run offline Linux apps in a separate Mac OS 9 workspace.
            ${setup ? "Install from verified local media and create a private Mac startup disk. No download is needed." :
            connected ? "Your other Macs stay unchanged." : "Setup connects the prepared workspace and turns Unclassic on."}</p>
        </div>
        <span class="managed-badge">${badge}</span>
      </div>
      ${status?.path ? `<div class="file-input">
        <span class="form-label">Workspace</span>
        <span class="file-path" title="${escapeAttr(status.path)}">${escapeHtml(status.path)}</span>
      </div>` : ""}
      ${problem ? `<div class="setup-callout error" role="alert">${escapeHtml(problem)}</div>` : ""}
      <div class="file-input">
        ${status ? button(primary, label, true, available) : ""}
        ${enabled ? button("disable", "Disable") : ""}
        ${connected ? button("uninstall", "Disconnect") : ""}
        ${problem ? button("status", "Check Again") : ""}
      </div>
      <p class="ss-text-muted" role="status">${pending === "setup" && setup ? "Checking the installation files and preparing your disk…" :
        pending === "open" ? "Opening workspace…" :
        status?.busy ? "Workspace opening or in use. In Finder, choose Special → Shut Down to finish." :
        enabled ? "Open Gallery → Linux Applications in Finder for Software Center or a selected app. Choose Special → Shut Down when finished." :
        connected ? "Enable Unclassic to open your workspace again." :
        "After setup, choose Open Workspace. In Finder, open Gallery → Linux Applications for Software Center and Terminal."}</p>
      <p class="ss-text-muted">Each boot, disks stay private unless you use <strong>Volume Sharing</strong>.
        All Linux apps can read and change the entire disk you share, including system files.</p>
      ${connected ? `<p class="ss-text-muted">Disable blocks new launches here. Disconnect also forgets the connection.
        Both keep your workspace, documents and any running session.</p>` : ""}
    </section>`;
}
