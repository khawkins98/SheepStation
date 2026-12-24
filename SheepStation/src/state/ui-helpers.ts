import { invoke } from "@tauri-apps/api/core";
import { listen } from "@tauri-apps/api/event";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import {
  renderAcknowledgementsBody,
  renderAcknowledgementsPackagesHtml,
  renderAcknowledgementsSearchStatus,
  type ThirdPartyAcknowledgements,
} from "../shared/acknowledgements.ts";
import { errorMessage } from "../shared/command-error.ts";
import {
  discTitleFor,
  rememberDiscTitle,
  type DiscTitleRecord,
} from "../shared/disc-titles.ts";
import { escapeHtml } from "../shared/escape.ts";
import { fileName } from "../shared/format.ts";
import { openModal, wireModalChoice } from "../shared/modal-shell.ts";
import { requestSoftwareCancellation } from "../shared/software-cancellation.ts";
import { measuredPercent, progressDetail, type StageProgress } from "../shared/stage-progress.ts";
import { showToast } from "../shared/toast.ts";
import { store } from "./app-store.ts";

const DISC_TITLES_STORAGE_KEY = "siliconsheep.discTitles";

export function loadDiscTitles(): DiscTitleRecord {
  try {
    const raw = localStorage.getItem(DISC_TITLES_STORAGE_KEY);
    return raw ? (JSON.parse(raw) as DiscTitleRecord) : {};
  } catch {
    return {};
  }
}

export function saveDiscTitle(path: string, title: string): void {
  try {
    const titles = rememberDiscTitle(loadDiscTitles(), path, title);
    localStorage.setItem(DISC_TITLES_STORAGE_KEY, JSON.stringify(titles));
  } catch {
    // Storage unavailable or full -- the disc still shows a filename fallback.
  }
}

/** The human label for a disc at `path` -- the remembered title, or the raw filename fallback. */
export function discLabelFor(path: string): string {
  return discTitleFor(loadDiscTitles(), path, fileName(path));
}

const DEFAULT_STORAGE_BUSY_DETAIL =
  "Copying disk images can take several minutes. This Mac stays untouched until it finishes.";

export function renderStorageBusy(): void {
  const existing = document.getElementById("storage-busy");
  const busy = store.storageBusy;
  if (!busy) {
    existing?.remove();
    return;
  }
  const overlay = existing ?? document.createElement("div");
  overlay.id = "storage-busy";
  overlay.className = "storage-busy";
  overlay.setAttribute("role", "status");
  overlay.setAttribute("aria-live", "polite");
  overlay.setAttribute("aria-busy", "true");
  const label = busy.label.endsWith("…") ? busy.label : `${busy.label}…`;
  overlay.innerHTML = `
    <div class="storage-busy__panel">
      <strong>${escapeHtml(label)}</strong>
      <p>${escapeHtml(busy.detail)}</p>
      ${busy.progress && measuredPercent(busy.progress) !== null
        ? `<progress max="100" value="${measuredPercent(busy.progress)}"></progress>`
        : busy.operationId ? `<progress></progress>` : ""}
      ${busy.operationId ? `<button class="btn btn-secondary" data-action="cancel-software"
        ${busy.cancelling ? "disabled" : ""}>${busy.cancelling ? "Cancelling…" : "Cancel"}</button>` : ""}
    </div>`;
  const renderedOperationId = busy.operationId;
  overlay.querySelector('[data-action="cancel-software"]')?.addEventListener("click", async () => {
    if (!renderedOperationId || store.storageBusy?.operationId !== renderedOperationId || store.storageBusy.cancelling) return;
    const operationId = renderedOperationId;
    const beforeCancellation = store.storageBusy;
    store.storageBusy = {
      ...store.storageBusy,
      cancelling: true,
      label: "Cancelling software operation…",
      detail: "Stopping and cleaning up its incomplete work.",
    };
    renderStorageBusy();
    const outcome = await requestSoftwareCancellation(
      () => invoke<boolean>("cancel_software_operation", { operationId }),
    );
    if (outcome.kind === "rejected" && store.storageBusy?.operationId === operationId) {
      store.storageBusy = {
        ...beforeCancellation,
        cancelling: false,
        detail: outcome.detail,
      };
      renderStorageBusy();
    }
  });
  if (!existing) document.body.appendChild(overlay);
}

export async function withStorageBusy<T>(
  vmId: string,
  label: string,
  work: () => Promise<T>,
  detail: string = DEFAULT_STORAGE_BUSY_DETAIL,
): Promise<T> {
  store.storageBusy = { vmId, label, detail };
  renderStorageBusy();
  try {
    return await work();
  } finally {
    store.storageBusy = null;
    renderStorageBusy();
    store.requestRender();
  }
}

export function setStorageBusyLabel(label: string, detail?: string): void {
  if (!store.storageBusy) return;
  store.storageBusy = { ...store.storageBusy, label, detail: detail ?? store.storageBusy.detail };
  renderStorageBusy();
}

export function setSoftwareProgress(progress: StageProgress): void {
  if (!store.storageBusy?.operationId) return;
  store.storageBusy = { ...store.storageBusy, progress, detail: progressDetail(progress) };
  renderStorageBusy();
}

export async function closeSoftwareCancellation(operationId: string | undefined): Promise<void> {
  if (operationId === undefined) return;
  const cancellationClosed = await invoke<boolean>("close_software_cancellation", { operationId });
  if (!cancellationClosed) throw new Error("__SHEEP_CANCELLED__");
  const currentBusy = store.storageBusy;
  if (currentBusy?.operationId === operationId) {
    store.storageBusy = {
      vmId: currentBusy.vmId,
      label: currentBusy.label,
      detail: currentBusy.detail,
      cancelling: false,
    };
    renderStorageBusy();
  }
}

export async function withSoftwareProgress<T>(operationId: string, work: () => Promise<T>): Promise<T> {
  const unlisten = await listen<StageProgress>(`software-progress-${operationId}`, (event) => {
    setSoftwareProgress(event.payload);
  });
  try {
    await invoke("begin_software_operation", { operationId });
    if (store.storageBusy) {
      store.storageBusy = { ...store.storageBusy, operationId };
      renderStorageBusy();
    }
    try {
      return await work();
    } finally {
      await invoke("finish_software_operation", { operationId });
    }
  } finally {
    unlisten();
  }
}

/**
 * Bring the main Library window forward and optionally reveal/select `vmId`.
 */
export async function bringLibraryWindowToFront(vmId?: string): Promise<void> {
  if (vmId) {
    store.revealLibraryMac(vmId);
    store.requestRender();
  }
  const thisWindow = getCurrentWindow();
  await thisWindow.show().catch(() => {});
  await thisWindow.unminimize().catch(() => {});
  await thisWindow.setFocus().catch(() => {});
}

/** Pull launch times from the supervisor; keep last known values on transient failure. */
export async function refreshLaunchTimes(): Promise<void> {
  try {
    const runs = await invoke<Record<string, {
      launchedAtMs: number;
      runId: number;
      unclassicDiskAttached?: boolean;
    }>>("get_vm_launch_times");
    store.vmLaunchTimestamps = new Map(Object.entries(runs).map(([id, run]) => [id, run.launchedAtMs]));
    store.unclassicDiskAttachedVmIds = new Set(
      Object.entries(runs)
        .filter(([, run]) => Boolean(run.unclassicDiskAttached))
        .map(([id]) => id),
    );
    for (const [id, run] of Object.entries(runs)) store.guestVmRuntimeStatusByVm.expectRun(id, run.runId);
  } catch {
    /* keep the last known times */
  }
}

export async function focusHelpWindow(): Promise<boolean> {
  const existing = await WebviewWindow.getByLabel("help");
  if (!existing) return false;
  await existing.show();
  await existing.unminimize();
  await existing.setFocus();
  return true;
}

export async function openHelpWindow(): Promise<void> {
  try {
    if (await focusHelpWindow()) return;
    const help = new WebviewWindow("help", {
      url: "index.html?help=1",
      title: "SheepStation Help",
      width: 960,
      height: 720,
      minWidth: 640,
      minHeight: 320,
      resizable: true,
    });
    await new Promise<void>((resolve) => {
      void help.once("tauri://created", () => resolve());
      void help.once("tauri://error", async (event) => {
        try {
          if (!(await focusHelpWindow())) {
            showToast(`Failed to open Help: ${errorMessage(event.payload)}`, "error");
          }
        } catch (err) {
          showToast(`Failed to open Help: ${errorMessage(err)}`, "error");
        } finally {
          resolve();
        }
      });
    });
  } catch (err) {
    showToast(`Failed to open Help: ${errorMessage(err)}`, "error");
  }
}

/** One independent Help window, shared by every Help button in the app. */
export async function showHelpWindow(): Promise<void> {
  if (store.helpOpening) return store.helpOpening;
  store.helpOpening = openHelpWindow().finally(() => {
    store.helpOpening = null;
  });
  return store.helpOpening;
}

export async function showAcknowledgementsModal(): Promise<void> {
  const existing = document.getElementById("acknowledgements-modal");
  if (existing) {
    existing.querySelector<HTMLElement>('[data-modal="ack-search"], [data-modal="close"]')?.focus();
    return;
  }
  if (store.acknowledgementsOpening) return;
  if (document.querySelector(".modal-overlay") !== null) {
    showToast("Close the open dialog before opening Third-Party Acknowledgements.", "info");
    return;
  }

  store.acknowledgementsOpening = true;
  let data: ThirdPartyAcknowledgements;
  try {
    data = await invoke<ThirdPartyAcknowledgements>("get_third_party_acknowledgements");
  } catch (err) {
    data = {
      packaged: false,
      credits: null,
      readme: null,
      manifest: null,
      warnings: [`Could not load third-party acknowledgements: ${errorMessage(err)}`],
      fallbackMessage:
        "See COPYING, COPYRIGHT, CREDITS.md, and SheepStation/DEVELOPMENT.md in the source repository.",
    };
  } finally {
    store.acknowledgementsOpening = false;
  }

  if (document.querySelector(".modal-overlay") !== null) {
    if (!document.getElementById("acknowledgements-modal")) {
      showToast("Close the open dialog before opening Third-Party Acknowledgements.", "info");
    }
    return;
  }

  await openModal<"closed">({
    id: "acknowledgements-modal",
    title: "Third-Party Acknowledgements",
    body: renderAcknowledgementsBody(data),
    panelClass: "modal-panel--wide",
    cancelValue: "closed",
    busy: () => null,
    wire(shell) {
      const search = shell.query<HTMLInputElement>('[data-modal="ack-search"]');
      const packages = shell.query<HTMLElement>('[data-modal="ack-packages"]');
      const status = shell.query<HTMLElement>('[data-modal="ack-search-status"]');
      if (search && packages && data.manifest) {
        const manifest = data.manifest;
        search.addEventListener("input", () => {
          packages.innerHTML = renderAcknowledgementsPackagesHtml(manifest, search.value);
          if (status) {
            status.textContent = renderAcknowledgementsSearchStatus(manifest, search.value);
          }
        });
      }
      const closeBtn = wireModalChoice(shell, "close", "closed");
      return search ?? closeBtn;
    },
  });
}
