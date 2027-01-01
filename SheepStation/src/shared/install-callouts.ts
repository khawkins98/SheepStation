/**
 * Library install-progress messages. Lead with the user's next step and keep failure details
 * available for troubleshooting. Completion copy describes removing the installer from the
 * next start; a stopped installer is not proof that installation finished. The backend records
 * success only after the system disk boots Mac OS 9.2.2 to the Finder on its own.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";

export type InstallPhase = "installer" | "pending" | "failed" | "installed";

export interface InstallCalloutInput {
  os93Setup?: string | null;
  phase: InstallPhase | string | null | undefined;
  vmId: string;
  running: boolean;
  /** The Mac was made by importing an existing system disk rather than installing. */
  imported: boolean;
  /** storage_topology === "native-separate-v1": installer ISO and system disk are separate. */
  separateInstaller: boolean;
  /** The backend's reason a validation start failed, if it recorded one. */
  failureDetail?: string | null;
}

const lastPhase = new Map<string, string>();
const justFinished = new Set<string>();

/**
 * Whether to tell the user this Mac's installation has just finished. True from the moment the
 * phase moves to "installed" while the app is open until that run ends, so the promised
 * "Installation complete" appears once and an already installed Mac never shows it.
 */
export function installJustFinished(vmId: string, phase: string, running: boolean): boolean {
  const before = lastPhase.get(vmId);
  lastPhase.set(vmId, phase);
  if (phase !== "installed" || (before === "installed" && !running)) justFinished.delete(vmId);
  else if (before !== undefined && before !== "installed" && running) justFinished.add(vmId);
  return justFinished.has(vmId);
}

function detail(text: string): string {
  return `<p class="ss-text-muted setup-callout__detail">${escapeHtml(text)}</p>`;
}

function button(action: string, vmId: string, label: string, primary = false): string {
  return `<button class="btn ${primary ? "btn-primary" : "btn-secondary"} btn-sm" data-action="${action}" data-id="${escapeAttr(vmId)}">${label}</button>`;
}

/** One callout for the Mac's install phase, or "" when there is nothing to say. */
export function renderInstallCallout(input: InstallCalloutInput): string {
  if (input.os93Setup) return "";
  const { phase, vmId, running, imported, separateInstaller } = input;
  if (phase === "installer") {
    if (running) {
      return `
        <div class="setup-callout" role="status">
          <strong>Installing Mac OS</strong>
          <p>Finish the Mac OS installation, then choose Shut Down inside Mac OS.</p>
        </div>`;
    }
    return `
        <div class="setup-callout" role="status">
          <strong>Finished installing Mac OS?</strong>
          <p>${separateInstaller
            ? "Eject the installer CD when installation is complete."
            : "Finish installation to use the new system. SheepStation makes a backup first."}</p>
          ${button("mark-installed", vmId, separateInstaller ? "Eject Installer CD…" : "Finish Installation…", true)}
        </div>`;
  }
  if (phase === "pending") {
    return `
        <div class="setup-callout" role="status">
          <strong>${running ? "Starting Mac OS…" : imported ? "Start this Mac once to check the copied system" : "Ready to start Mac OS"}</strong>
          <p>${running ? "Mac OS is starting from this Mac's own disk." : imported ? "Start this Mac to check the copied system disk." : "The installer CD is ejected. Start this Mac to use your installed system."}</p>
          ${running || imported ? "" : button("boot-installer-again", vmId, "Boot Installer Again")}
        </div>`;
  }
  if (phase === "failed") {
    const nextStep = running || imported
      ? "Start this Mac again to try once more."
      : "Start the installer again to repair the installation. If you moved the installer file, choose Locate Installer ISO… first.";
    return `
        <div class="setup-callout error" role="alert">
          <strong>${imported ? "The copied system disk did not start up" : "Mac OS did not start up from the installed disk"}</strong>
          <p>${escapeHtml(nextStep)}</p>
          ${detail(input.failureDetail || "The Mac stopped before Mac OS 9.2.2 reached a settled Finder desktop.")}
          ${running || imported ? "" : `${button("boot-installer-again", vmId, "Boot Installer Again", true)}
          ${button("locate-native-installer", vmId, "Locate Installer ISO…")}`}
        </div>`;
  }
  if (phase === "installed") {
    const repair = !running && separateInstaller && !imported;
    return `
        <div class="setup-callout success" role="status">
          <strong>${imported ? "Your copied system disk works" : "Installation complete"}</strong>
          <p>Mac OS 9.2.2 is ready to use. Your files and settings are saved on this Mac's disk.${imported ? " The disk image you imported from is left untouched." : ""}</p>
          ${repair ? `${button("boot-installer-again", vmId, "Boot Installer Again for Repair")}
          ${button("locate-native-installer", vmId, "Locate Installer ISO…")}` : ""}
        </div>`;
  }
  return "";
}
