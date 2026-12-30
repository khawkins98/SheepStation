/**
 * Per-Mac Automation (MCP) settings page renderer (#162 D3).
 */
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import type { McpControlStatus, VmProfile } from "../shared/ipc-types.ts";
import { renderMcpControlBanner } from "../shared/mcp-consent.ts";

export function renderMacAutomationPage(
  vm: VmProfile,
  running: boolean,
  controlStatus: McpControlStatus | null,
): string {
  const enabled = Boolean(vm.allow_mcp_automation) && !vm.disposable;
  const spareNotice = vm.disposable
    ? `<div class="setup-callout" role="note" data-spare-automation-notice>
         <strong>Disabled on a disposable Spare Mac.</strong>
         <p>Automation (MCP) and inherited client grants are stripped so this disposable copy cannot be driven by external clients.</p>
       </div>`
    : "";
  const runningNotice = running && enabled
    ? `<div class="setup-callout" role="status" data-mcp-running-notice>
         <strong>Host-side MCP tools are active immediately.</strong>
         <p>If you just enabled automation, use Shut Down and Start to activate Guest Agent actions (C2).</p>
       </div>`
    : "";

  return `
    <div class="mcp-mac-page">
      ${spareNotice}
      <div class="unclassic-mac-card">
        <label class="unclassic-toggle-row" for="setting-allow-mcp-automation">
          <span class="unclassic-toggle-copy">
            <strong>Allow automation (MCP)</strong>
            <span class="ss-text-muted" id="mcp-automation-help">Off by default. Lets paired local MCP clients request permission to inspect or control this Mac. Physical mouse or keyboard input always pauses automation.</span>
          </span>
          <input type="checkbox"
                 class="unclassic-switch"
                 id="setting-allow-mcp-automation"
                 role="switch"
                 aria-describedby="mcp-automation-help"
                 ${enabled ? "checked" : ""}
                 ${vm.disposable ? "disabled" : ""} />
        </label>
        ${runningNotice}
      </div>
      ${renderMcpControlBanner(controlStatus, vm.id)}
      <section class="overview-section" aria-labelledby="mcp-mac-clients-heading">
        <div class="overview-section__heading">
          <div>
            <h3 id="mcp-mac-clients-heading">Paired MCP clients and audit log</h3>
            <p>Pair Claude Desktop, Cursor, Codex, or another local MCP client, revoke tokens, and review every recorded call or refusal in SheepStation Settings.</p>
          </div>
        </div>
        <div class="hardware-page-actions">
          <button type="button" class="btn btn-secondary" data-action="open-app-settings">Manage Paired Clients &amp; Audit Log…</button>
        </div>
      </section>
      <p class="ss-text-muted">Bundle identifier: <code>${escapeAttr(vm.id)}</code> (${escapeHtml(running ? "Running" : "Stopped")})</p>
    </div>`;
}
