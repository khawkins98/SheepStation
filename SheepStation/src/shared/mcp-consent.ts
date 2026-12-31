/**
 * Accessible MCP consent prompt modal, running-Mac active-control banner, and client config helpers (#162 D3).
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import type { McpControlStatus, PendingConsentPrompt } from "./ipc-types.ts";
import { openModal } from "./modal-shell.ts";

export const MCP_CONSENT_CAPABILITY_LABELS: Record<string, string> = {
  observe_ui: "Observe UI structure",
  share_screen: "Share screen content",
  control_input: "Control keyboard and mouse",
  agent_verbs: "Run Guest Agent actions",
  read_files: "Read files in Mac OS 9",
  run_scripts: "Run AppleScript in Mac OS 9",
  lifecycle: "Control Mac lifecycle",
};

/** Show control state while a client is attached, and while a user's pause outlives its client. */
export function isMcpControlVisible(status: McpControlStatus): boolean {
  return status.active || status.manuallyPaused;
}

export function formatMcpControlStatusText(status: McpControlStatus): string {
  if (status.pausedByUser) {
    const reason = status.pausedReason?.trim();
    if (!status.clientName) return reason || "Automation paused by user";
    return reason
      ? `${status.clientName} paused: ${reason}`
      : `${status.clientName} paused by user interaction`;
  }
  return `Remote Control active: ${status.clientName}`;
}

export function renderMcpControlBanner(
  status: McpControlStatus | null,
  vmId: string,
): string {
  if (!status || !isMcpControlVisible(status)) return "";
  const id = escapeAttr(vmId);
  const client = escapeHtml(status.clientName);
  const stateCopy = formatMcpControlStatusText(status);
  return `
    <div class="mcp-control-banner ${status.pausedByUser ? "mcp-control-banner--paused" : ""}"
         role="status"
         aria-live="polite"
         aria-label="Automation control status${client ? ` for ${client}` : ""}"
         data-mcp-control-banner="${id}">
      <div class="mcp-control-banner__copy">
        <strong>${status.pausedByUser ? "Automation paused" : "Remote Control active"}</strong>
        <span>${escapeHtml(stateCopy)}</span>
      </div>
      <div class="mcp-control-banner__actions">
        ${status.pausedByUser
          ? `<button type="button" class="btn btn-secondary btn-sm" data-action="mcp-resume-control" data-id="${id}">Resume</button>`
          : `<button type="button" class="btn btn-secondary btn-sm" data-action="mcp-pause-control" data-id="${id}">Pause</button>`}
        ${status.active
          ? `<button type="button" class="btn btn-danger btn-sm" data-action="mcp-stop-control" data-id="${id}">Stop Control</button>`
          : ""}
      </div>
    </div>`;
}

export function renderConsentPromptBody(prompt: PendingConsentPrompt): string {
  const capLabel = MCP_CONSENT_CAPABILITY_LABELS[prompt.capability] ?? prompt.capabilityLabel;
  return `
    <div class="mcp-consent-dialog" data-consent-request-id="${escapeAttr(prompt.requestId)}">
      <div class="mcp-consent-dialog__meta">
        <span class="mcp-badge">${escapeHtml(capLabel)}</span>
        <span class="ss-text-muted">Mac: ${escapeHtml(prompt.vmName)}</span>
      </div>
      <p id="mcp-consent-desc">${escapeHtml(prompt.body)}</p>
      <div class="modal-panel__actions mcp-consent-dialog__actions">
        <button type="button" class="btn btn-secondary" data-consent-decision="deny">Deny</button>
        <button type="button" class="btn btn-secondary" data-consent-decision="deny_session">Deny for This Session</button>
        ${prompt.sessionOnly
          ? `<button type="button" class="btn btn-primary" data-consent-decision="allow_session">Allow This Session</button>`
          : `<button type="button" class="btn btn-secondary" data-consent-decision="allow_session">Allow This Session</button>
        <button type="button" class="btn btn-primary" data-consent-decision="allow_always">Always Allow</button>`}
      </div>
    </div>`;
}

export type ConsentChoice = "deny" | "deny_session" | "allow_session" | "allow_always";

export async function promptUserForConsent(
  prompt: PendingConsentPrompt,
  signal?: AbortSignal,
): Promise<ConsentChoice | null> {
  if (signal?.aborted) return null;
  let onAbort: (() => void) | undefined;
  return openModal<ConsentChoice | null>({
    id: "mcp-consent-modal",
    title: prompt.title,
    role: "alertdialog",
    describedBy: "mcp-consent-desc",
    cancelValue: "deny",
    busy: () => null,
    body: renderConsentPromptBody(prompt),
    wire: (shell) => {
      const decisions: ConsentChoice[] = ["deny", "deny_session", "allow_session", "allow_always"];
      onAbort = () => shell.resolveWith(null);
      if (signal) {
        signal.addEventListener("abort", onAbort, { once: true });
      }
      const finish = (decision: ConsentChoice) => {
        shell.resolveWith(decision);
      };
      for (const decision of decisions) {
        shell
          .query<HTMLButtonElement>(`[data-consent-decision="${decision}"]`)
          ?.addEventListener("click", () => finish(decision));
      }
      return shell.query<HTMLButtonElement>('[data-consent-decision="deny"]');
    },
  }).finally(() => {
    if (signal && onAbort) {
      signal.removeEventListener("abort", onAbort);
    }
  });
}

export function buildMcpClientConfigSnippet(bridgeBinaryHint: string): string {
  const snippet = {
    mcpServers: {
      sheepstation: {
        command: bridgeBinaryHint,
        env: {
          SHEEPSTATION_MCP_TOKEN: "<PASTE_TOKEN_ONCE>",
        },
      },
    },
  };
  return JSON.stringify(snippet, null, 2);
}
