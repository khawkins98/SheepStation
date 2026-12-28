/**
 * Accessible Hybrid Application approval prompt modal.
 *
 * Security invariants:
 * - Renders all untrusted fields strictly through `escapeHtml` / `escapeAttr`.
 * - "Trust Publisher" is rendered and accepted ONLY when `hasValidSig === true`
 *   AND `publisherId` + lowercase 64-hex `pubkeySha256` pass strict validation.
 * - No `data-action` attributes inside modal markup (uses `data-hybrid-decision`
 *   per `modal-shell.ts` contract so background re-renders cannot double-bind).
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import type { HybridPendingApproval } from "./ipc-types.ts";
import { openModal } from "./modal-shell.ts";

export type HybridApprovalChoice = "deny" | "allow_version" | "trust_publisher";

export const HYBRID_SANDBOX_STATEMENT =
  "Sandboxed compute only: no host file, clipboard, or network access.";

export function isValidPackageId(id: string): boolean {
  return /^[a-z0-9][a-z0-9._-]{0,63}$/.test(id);
}

export function isValidPublisherId(id: string): boolean {
  return /^[a-zA-Z0-9._-]{1,64}$/.test(id);
}

export function isValidLowercaseHexSha256(hex: string): boolean {
  return /^[0-9a-f]{64}$/.test(hex);
}

export function formatDigestShort(digest: string): string {
  if (digest.length <= 24) return digest;
  return `${digest.slice(0, 12)}…${digest.slice(-8)}`;
}

export function canTrustPublisher(pending: HybridPendingApproval): boolean {
  return (
    pending.hasValidSig === true &&
    isValidPublisherId(pending.publisherId) &&
    isValidLowercaseHexSha256(pending.pubkeySha256)
  );
}

export function renderHybridApprovalBody(pending: HybridPendingApproval): string {
  const allowTrust = canTrustPublisher(pending);
  const sigBadge = allowTrust
    ? `Signed by ${escapeHtml(pending.publisherId)}`
    : "Unsigned local package";
  const sigDetailHtml = allowTrust
    ? `
      <details class="hybrid-approval-dialog__details">
        <summary>Publisher key: <code>${escapeHtml(formatDigestShort(pending.pubkeySha256))}</code></summary>
        <code class="hybrid-approval-dialog__digest">${escapeHtml(pending.pubkeySha256)}</code>
      </details>`
    : "";
  const memLabel = `${escapeHtml(String(pending.requestedMemMib))} MiB`;
  const tileLabel = pending.allowTiles ? "Requested (viewport tiles)" : "Not requested";

  return `
    <div class="hybrid-approval-dialog" data-hybrid-digest="${escapeAttr(pending.packageDigest)}">
      <div class="hybrid-approval-dialog__meta">
        <span class="mcp-badge">${sigBadge}</span>
        <span class="ss-text-muted">Memory limit: ${memLabel}</span>
        <span class="ss-text-muted">Tiles: ${tileLabel}</span>
      </div>
      <div class="hybrid-approval-dialog__identity">
        <div><strong>Package:</strong> <code>${escapeHtml(pending.packageId)}</code></div>
        <details class="hybrid-approval-dialog__details">
          <summary>SHA-256: <code>${escapeHtml(formatDigestShort(pending.packageDigest))}</code></summary>
          <code class="hybrid-approval-dialog__digest">${escapeHtml(pending.packageDigest)}</code>
        </details>
        ${sigDetailHtml}
      </div>
      <p id="hybrid-approval-desc" class="hybrid-approval-dialog__boundary">${escapeHtml(HYBRID_SANDBOX_STATEMENT)}</p>
      <div class="modal-panel__actions hybrid-approval-dialog__actions">
        <button type="button" class="btn btn-secondary" data-hybrid-decision="deny">Deny</button>
        <button type="button" class="btn btn-primary" data-hybrid-decision="allow_version">Allow This Version</button>
        ${allowTrust
          ? '<button type="button" class="btn btn-secondary" data-hybrid-decision="trust_publisher">Trust Publisher</button>'
          : ""}
      </div>
    </div>`;
}

export async function promptUserForHybridApproval(
  pending: HybridPendingApproval,
  signal?: AbortSignal,
): Promise<HybridApprovalChoice> {
  if (signal?.aborted) return "deny";
  const allowTrust = canTrustPublisher(pending);
  let onAbort: (() => void) | undefined;
  return openModal<HybridApprovalChoice>({
    id: "hybrid-approval-modal",
    title: "Allow Hybrid Application?",
    role: "alertdialog",
    describedBy: "hybrid-approval-desc",
    cancelValue: "deny",
    busy: () => null,
    body: renderHybridApprovalBody(pending),
    wire: (shell) => {
      onAbort = () => shell.resolveWith("deny");
      if (signal) {
        signal.addEventListener("abort", onAbort, { once: true });
      }
      const finish = (choice: HybridApprovalChoice) => {
        if (choice === "trust_publisher" && !allowTrust) {
          shell.resolveWith("deny");
          return;
        }
        shell.resolveWith(choice);
      };
      shell
        .query<HTMLButtonElement>('[data-hybrid-decision="deny"]')
        ?.addEventListener("click", () => finish("deny"));
      shell
        .query<HTMLButtonElement>('[data-hybrid-decision="allow_version"]')
        ?.addEventListener("click", () => finish("allow_version"));
      if (allowTrust) {
        shell
          .query<HTMLButtonElement>('[data-hybrid-decision="trust_publisher"]')
          ?.addEventListener("click", () => finish("trust_publisher"));
      }
      return shell.query<HTMLButtonElement>('[data-hybrid-decision="deny"]');
    },
  }).finally(() => {
    if (signal && onAbort) {
      signal.removeEventListener("abort", onAbort);
    }
  });
}
