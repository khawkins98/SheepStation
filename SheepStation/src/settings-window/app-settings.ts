import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import {
  renderAppSettings,
  type AppSettingsContext,
  type EmulatorEngineStatus,
  type StagedCacheStatus,
} from "../settings/app-settings.ts";
import { formatCacheSize } from "../settings/app-settings.ts";
import {
  unclassicActions,
  unclassicSettings,
  type UnclassicRuntimeStatus,
} from "../settings/unclassic.ts";
import { askConfirm } from "../shared/ask.ts";
import { errorMessage } from "../shared/command-error.ts";
import { engineWarning } from "../shared/engine-warning.ts";
import { escapeHtml } from "../shared/escape.ts";
import type { EmulatorStatus } from "../shared/ipc-types.ts";
import { openModal, wireModalChoice, type ModalShell } from "../shared/modal-shell.ts";
import { pickFile } from "../shared/pick-file.ts";
import { renderPrintToHostModalBody, selectedCupsPrinterFromSelect } from "../shared/print-actions.ts";
import { showToast } from "../shared/toast.ts";
import { store } from "../state/app-store.ts";

export const unclassic = unclassicSettings(async (action) => {
  switch (action) {
    case "status":
      return await invoke<UnclassicRuntimeStatus>("unclassic_runtime_status");
    case "install": {
      showToast("Downloading and verifying UnClassic Linux Runtime…", "info", 8000);
      const status = await invoke<UnclassicRuntimeStatus>("install_unclassic_runtime");
      showToast("UnClassic Linux Runtime installed", "success", 6000);
      return status;
    }
    case "remove": {
      const status = await invoke<UnclassicRuntimeStatus>("remove_unclassic_runtime");
      showToast("Removed UnClassic Linux Runtime", "success", 6000);
      return status;
    }
  }
}, () => store.requestRender());

export function appSettingsContext(): AppSettingsContext {
  return {
    unclassic: unclassic.view,
    engine: store.appSettingsEngine,
    library: store.appSettingsLibrary,
    expertMode: store.developerToolsEnabled,
    quarantineDetected: store.quarantineDetected,
    stagedCache: store.appSettingsCache,
    clearingCache: store.appSettingsClearing,
  };
}

export function renderAppSettingsView(): string {
  return renderAppSettings(appSettingsContext());
}

export async function refreshAppSettings(): Promise<void> {
  try {
    store.appSettingsEngine = await invoke<EmulatorEngineStatus>("check_emulator_status");
  } catch {
    store.appSettingsEngine = { found: false, path: "", detail: "Could not check for SheepShaver." };
  }
  try {
    store.appSettingsLibrary = await invoke<{ path: string; exists: boolean }>("library_location");
  } catch {
    store.appSettingsLibrary = null;
  }
  try {
    store.appSettingsCache = await invoke<StagedCacheStatus>("staged_cache_status");
  } catch {
    store.appSettingsCache = null;
  }
  store.requestRender();
}

const APP_SETTINGS_LABEL = "app-settings";

export async function focusAppSettings(): Promise<boolean> {
  const existing = await WebviewWindow.getByLabel(APP_SETTINGS_LABEL);
  if (!existing) return false;
  try {
    await existing.show();
    await existing.unminimize();
    await existing.setFocus();
  } catch {
    showToast("Settings is already open, but macOS could not bring it forward.", "error");
  }
  return true;
}

export async function openAppSettingsWindow(): Promise<void> {
  if (store.appSettingsOpening) return store.appSettingsOpening;
  store.appSettingsOpening = (async () => {
    if (await focusAppSettings()) return;
    try {
      const win = new WebviewWindow(APP_SETTINGS_LABEL, {
        url: "index.html?appsettings=1",
        title: "SheepStation Settings",
        width: 640,
        height: 560,
        resizable: true,
        minWidth: 520,
        minHeight: 420,
        maximizable: false,
      });
      win.once("tauri://error", async (event) => {
        if (await focusAppSettings()) return;
        showToast(`Failed to open Settings: ${errorMessage(event.payload)}`, "error");
      });
    } catch (e) {
      if (await focusAppSettings()) return;
      showToast(`Failed to open Settings: ${errorMessage(e)}`, "error");
    }
  })().finally(() => {
    store.appSettingsOpening = null;
  });
  return store.appSettingsOpening;
}

export async function loadDeveloperTools(): Promise<void> {
  try {
    store.developerToolsEnabled = await invoke<boolean>("get_developer_tools");
  } catch {
    store.developerToolsEnabled = false;
  }
}

export async function runInstallPdfConverter(): Promise<void> {
  if (store.pdfConverterBusy) return;
  store.pdfConverterBusy = "install";
  store.requestRender();
  showToast("Downloading and verifying PDF converter…", "info", 8000);
  try {
    store.engineStatus = await invoke<EmulatorStatus>("install_pdf_converter");
    showToast("PDF converter installed — future print jobs will save as PDF", "success", 6000);
  } catch (err) {
    showToast(`Could not install PDF converter: ${errorMessage(err)}`, "error", 10000);
  } finally {
    store.pdfConverterBusy = null;
    store.requestRender();
  }
}

export async function promptPrintToHostPrinter(
  filePath: string,
  filename: string,
  vmId: string | null,
): Promise<void> {
  const printers = await invoke<string[]>("list_host_printers").catch(() => [] as string[]);
  const submit = (shell: ModalShell<string | null | undefined>) => {
    if (shell.isBlocked()) return;
    const select = shell.query<HTMLSelectElement>("#cups-printer-select");
    shell.resolveWith(selectedCupsPrinterFromSelect(select?.value ?? ""));
  };
  const chosenPrinter = await openModal<string | null | undefined>({
    id: "print-to-host-modal",
    title: "Print to macOS Printer",
    cancelValue: undefined,
    busy: () => store.storageBusy,
    body: renderPrintToHostModalBody({ filename, printers }),
    onSubmit: submit,
    wire: (shell) => {
      shell.query<HTMLElement>('[data-modal="print"]')?.addEventListener("click", () => submit(shell));
      return shell.query<HTMLSelectElement>("#cups-printer-select");
    },
  });
  if (chosenPrinter === undefined) return;
  try {
    await invoke("print_printed_file", {
      path: filePath,
      printerName: chosenPrinter,
      vmId,
    });
    const destLabel = chosenPrinter ?? "System Default Printer";
    showToast(`Sent "${filename}" to ${destLabel}`, "success", 5000);
  } catch (err) {
    showToast(`Could not print ${filename}: ${errorMessage(err)}`, "error");
  }
}

export function bindAppSettingsEvents(): void {
  document.getElementById("app-setting-expert-mode")?.addEventListener("change", async (ev) => {
    const enabled = (ev.target as HTMLSelectElement).value === "on";
    try {
      await invoke("set_developer_tools", { enabled });
      store.developerToolsEnabled = enabled;
      await emit("developer-tools-changed", { enabled });
      store.requestRender();
    } catch (err) {
      showToast(`Could not change expert mode: ${errorMessage(err)}`, "error", 6000);
    }
  });
}

export async function handleAppSettingsAction(
  action: string,
  target: HTMLElement,
  event: Event,
  onChooseEmulatorWizardRefresh?: () => Promise<void>,
): Promise<boolean> {
  switch (action) {
    case "choose-emulator": {
      const path = await pickFile("Choose SheepShaver Binary");
      if (path) {
        try {
          const status = await invoke<EmulatorStatus>("set_emulator_binary_path", { path });
          store.emulatorUnavailable = false;
          store.engineStatus = status;
          store.quarantineDetected = await invoke<boolean>("check_quarantine");
          const warning = engineWarning(status);
          if (warning) showToast(`Using SheepShaver at ${status.path}. ${warning}`, "info", 15000);
          else showToast(`Using SheepShaver at ${status.path}`, "success", 10000);
          if (store.currentView === "wizard" && store.wizardState.machineTarget === "newworld") {
            await onChooseEmulatorWizardRefresh?.();
          } else if (store.currentView === "app-settings") {
            await refreshAppSettings();
          } else {
            store.errorBanner = store.errorBannerVmId ? "SheepShaver is ready. Retry Start." : null;
            store.pendingFocusSelector = store.errorBannerVmId ? "#launch-recovery" : "";
            store.requestRender();
          }
        } catch (err) {
          store.emulatorUnavailable = true;
          if (store.currentView === "wizard" && store.wizardState.machineTarget === "newworld") {
            store.wizardState.targetReady = false;
            store.wizardState.targetDetail = errorMessage(err);
            store.pendingFocusSelector = "#wizard-step-title";
          } else {
            store.errorBanner = errorMessage(err);
            store.pendingFocusSelector = "#launch-recovery";
          }
          store.requestRender();
        }
      }
      return true;
    }

    case "use-bundled-emulator": {
      try {
        const status = await invoke<EmulatorStatus>("use_bundled_emulator");
        store.emulatorUnavailable = !status.found;
        store.engineStatus = status;
        store.quarantineDetected = status.found ? await invoke<boolean>("check_quarantine") : false;
        showToast(status.detail, status.found ? "success" : "error", 8000);
      } catch (err) {
        showToast(`Could not switch to the built-in engine: ${errorMessage(err)}`, "error", 9000);
      }
      if (store.currentView === "app-settings") await refreshAppSettings();
      else store.requestRender();
      return true;
    }

    case "reveal-staged-cache":
      await invoke("reveal_staged_cache").catch((err) =>
        showToast(`Could not open that folder: ${errorMessage(err)}`, "error", 6000));
      return true;

    case "unclassic": {
      if (
        (store.currentView !== "app-settings" && store.currentView !== "settings")
        || target.getAttribute("aria-disabled") === "true"
        || (target as HTMLButtonElement).disabled
      ) return true;
      if (event instanceof MouseEvent && event.detail > 1) return true;
      const operation = unclassicActions.find((name) => name === target.dataset.unclassic);
      if (!operation) return true;
      if (operation === "remove") {
        if (unclassic.view.status?.activeUnclassicMac) return true;
        const confirmed = await askConfirm({
          id: "remove-unclassic-modal",
          title: "Remove UnClassic Linux Runtime?",
          body: `
            <p>SheepStation moves the runtime and saved Linux files into an UnClassic Recovery folder beside the runtime location. Your Mac startup disks and shortcuts stay in place.</p>
            <p class="ss-text-muted">The recovery folder still uses disk space. Reinstalling starts with a fresh Linux disk. It won’t restore your old files automatically.</p>`,
          confirmLabel: "Remove Runtime",
          destructive: true,
          opener: target,
          busy: () => store.storageBusy,
        });
        if (!confirmed) return true;
      }
      await unclassic.run(operation);
      return true;
    }

    case "clear-staged-cache": {
      const cache = store.appSettingsCache;
      if (!cache) return true;
      const freeable = cache.entries - cache.inUse;
      const confirmed = await openModal<boolean>({
        id: "clear-cache-modal",
        title: "Empty downloaded software?",
        cancelValue: false,
        opener: target,
        busy: () => store.storageBusy,
        body: `
          <p>This deletes ${freeable} prepared item${freeable === 1 ? "" : "s"}, freeing about
            ${escapeHtml(formatCacheSize(cache.bytes))}.</p>
          ${cache.inUse > 0
            ? `<p class="ss-text-muted">${cache.inUse} item${cache.inUse === 1 ? " is" : "s are"}
               in a Mac's drive right now and will be kept.</p>`
            : ""}
          <p class="ss-text-muted">Nothing is lost for good -- anything you use again is
            downloaded and prepared again.</p>
          <div class="modal-panel__actions">
            <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
            <button class="btn btn-primary" data-modal="clear">Empty</button>
          </div>`,
        wire: (shell) => wireModalChoice(shell, "clear", true),
      });
      if (!confirmed) return true;
      store.appSettingsClearing = true;
      store.requestRender();
      try {
        store.appSettingsCache = await invoke<StagedCacheStatus>("clear_staged_cache");
        showToast("Emptied.", "success", 2500);
      } catch (err) {
        showToast(`Could not empty that folder: ${errorMessage(err)}`, "error", 6000);
      } finally {
        store.appSettingsClearing = false;
        store.requestRender();
      }
      return true;
    }

    case "open-app-settings":
      await openAppSettingsWindow();
      return true;

    default:
      return false;
  }
}
