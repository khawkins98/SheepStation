/**
 * Print-saved notification actions and user-initiated macOS CUPS printer picker.
 *
 * UX reference: Edward Mendelson (`macos9osx.html` "Print to OSX/macOS") for routing
 * Classic Mac OS print output to a host macOS printer queue on explicit user request.
 * Never auto-prints: host printing only runs after the user clicks Print… and confirms
 * the destination dialog.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import type { ToastAction } from "./toast.ts";

export interface PrintSavedActionsOptions {
  format: string;
  filePath?: string | null;
  canInstallConverter: boolean;
  onOpen: () => void;
  onReveal: () => void;
  onPrint: () => void;
  onInstallConverter: () => void;
}

export function buildPrintSavedToastActions(
  options: PrintSavedActionsOptions,
): ToastAction[] | undefined {
  if (!options.filePath) return undefined;
  if (options.format === "pdf") {
    return [
      {
        label: "Open PDF",
        primary: true,
        onClick: options.onOpen,
      },
      {
        label: "Show in Finder",
        onClick: options.onReveal,
      },
      {
        label: "Print…",
        onClick: options.onPrint,
      },
    ];
  }
  return [
    {
      label: "Show in Finder",
      primary: true,
      onClick: options.onReveal,
    },
    ...(options.canInstallConverter
      ? [
          {
            label: "Install PDF Converter",
            onClick: options.onInstallConverter,
          },
        ]
      : []),
  ];
}

export function selectedCupsPrinterFromSelect(rawValue: string): string | null {
  const trimmed = rawValue.trim();
  return trimmed.length > 0 ? trimmed : null;
}

export function renderPrintToHostModalBody(options: {
  filename: string;
  printers: string[];
}): string {
  const printerOptions = options.printers
    .map(
      (name) =>
        `<option value="${escapeAttr(name)}">${escapeHtml(name)}</option>`,
    )
    .join("");
  const emptyNote =
    options.printers.length === 0
      ? `<p class="ss-text-muted">No named macOS printer queues were listed by CUPS; System Default Printer will be used.</p>`
      : "";
  return `
      <p>Send <strong>${escapeHtml(options.filename)}</strong> to a macOS printer.</p>
      <div class="form-group">
        <label for="cups-printer-select">macOS Printer</label>
        <select class="input" id="cups-printer-select">
          <option value="">System Default Printer</option>
          ${printerOptions}
        </select>
      </div>
      ${emptyNote}
      <div class="modal-panel__actions">
        <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
        <button class="btn btn-primary" data-modal="print">Print</button>
      </div>`;
}
