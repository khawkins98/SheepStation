import { invoke } from "@tauri-apps/api/core";
import { emit, emitTo } from "@tauri-apps/api/event";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import {
  renderAppSettings,
  validateHostWebViewProfileId,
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
import { askConfirm, askText } from "../shared/ask.ts";
import { errorMessage } from "../shared/command-error.ts";
import { engineWarning } from "../shared/engine-warning.ts";
import { escapeHtml } from "../shared/escape.ts";
import type {
  EmulatorStatus,
  HostWebViewSettingsView,
  HybridPolicyView,
  McpAuditEntry,
  McpEndpointInfo,
  McpPairResult,
  McpPairedClientView,
} from "../shared/ipc-types.ts";
import { buildMcpClientConfigSnippet } from "../shared/mcp-consent.ts";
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
    mcp: {
      status: store.mcpStatus,
      clients: store.mcpClients,
      audit: store.mcpAuditEntries,
      filterClient: store.mcpAuditFilterClient,
      filterVm: store.mcpAuditFilterVm,
      vms: store.vms.map((v) => ({ id: v.id, name: v.name })),
    },
    hostWebView: {
      settings: store.hostWebViewSettings,
      error: store.hostWebViewError,
      busy: store.hostWebViewBusy,
      statusMessage: store.hostWebViewStatusMessage,
      statusKind: store.hostWebViewStatusKind,
      profileDraft: store.hostWebViewProfileDraft,
    },
    hybrid: {
      policy: store.hybridPolicy,
      error: store.hybridPolicyError,
      busy: store.hybridBusy,
    },
  };
}

export function renderAppSettingsView(): string {
  return renderAppSettings(appSettingsContext());
}

export async function refreshMcpAppSettings(): Promise<void> {
  try {
    store.mcpStatus = await invoke<McpEndpointInfo>("mcp_get_status");
  } catch {
    store.mcpStatus = null;
  }
  try {
    store.mcpClients = await invoke<McpPairedClientView[]>("mcp_list_clients");
  } catch {
    store.mcpClients = [];
  }
  try {
    store.mcpAuditEntries = await invoke<McpAuditEntry[]>("mcp_query_audit", {
      clientId: store.mcpAuditFilterClient || null,
      vmId: store.mcpAuditFilterVm || null,
      limit: 100,
    });
  } catch {
    store.mcpAuditEntries = [];
  }
}

export async function refreshHostWebViewAppSettings(): Promise<void> {
  store.hostWebViewStatusMessage = null;
  store.hostWebViewStatusKind = null;
  store.hostWebViewProfileDraft = null;
  try {
    store.hostWebViewSettings = await invoke<HostWebViewSettingsView>("get_host_webview_settings");
    store.hostWebViewError = null;
  } catch (err) {
    store.hostWebViewSettings = null;
    store.hostWebViewError = errorMessage(err);
  }
}

export async function refreshHybridAppSettings(): Promise<void> {
  try {
    store.hybridPolicy = await invoke<HybridPolicyView>("get_hybrid_policy");
    store.hybridPolicyError = null;
  } catch (err) {
    store.hybridPolicy = null;
    store.hybridPolicyError = errorMessage(err);
  }
}

export async function applyHostWebViewSettings(
  enabled: boolean,
  profileId: string | null,
  successMessage: string,
  options: { clearDraft?: boolean } = {},
): Promise<void> {
  if (store.hostWebViewBusy) return;
  store.hostWebViewBusy = true;
  store.hostWebViewStatusMessage = null;
  store.hostWebViewStatusKind = null;
  store.requestRender();
  try {
    store.hostWebViewSettings = await invoke<HostWebViewSettingsView>("set_host_webview_settings", {
      enabled,
      profileId,
    });
    if (options.clearDraft || profileId === null) {
      store.hostWebViewProfileDraft = null;
    }
    store.hostWebViewError = null;
    store.hostWebViewStatusMessage = successMessage;
    store.hostWebViewStatusKind = "success";
  } catch (err) {
    const msg = errorMessage(err);
    store.hostWebViewStatusMessage = msg;
    store.hostWebViewStatusKind = "error";
    showToast(`Could not update Host Web Service settings: ${msg}`, "error", 6000);
  } finally {
    store.hostWebViewBusy = false;
    store.requestRender();
  }
}

export async function saveHostWebViewProfileIdFromInput(): Promise<void> {
  if (store.hostWebViewBusy) return;
  const settings = store.hostWebViewSettings;
  if (!settings) return;
  const input = document.getElementById("host-webview-profile-id") as HTMLInputElement | null;
  if (input) {
    store.hostWebViewProfileDraft = input.value;
  }
  const rawValue = store.hostWebViewProfileDraft ?? "";
  const nextProfileId = rawValue.trim();
  const validationError = validateHostWebViewProfileId(nextProfileId);
  if (validationError) {
    store.hostWebViewProfileDraft = rawValue;
    store.hostWebViewStatusMessage = validationError;
    store.hostWebViewStatusKind = "error";
    store.requestRender();
    return;
  }
  await applyHostWebViewSettings(
    settings.enabled,
    nextProfileId,
    `Saved profile ID "${nextProfileId}".`,
    { clearDraft: true },
  );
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
  await refreshMcpAppSettings();
  await refreshHostWebViewAppSettings();
  await refreshHybridAppSettings();
  store.requestRender();
}

const APP_SETTINGS_LABEL = "app-settings";
export const OPEN_APP_SETTINGS_EVENT = "open-app-settings-window";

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
  // Auxiliary windows (such as configuration-*) do not hold create-webview-window
  // capability; delegate window creation/focus to the main Library window.
  if (store.isSettingsWindow || store.isAssistantWindow) {
    await emitTo("main", OPEN_APP_SETTINGS_EVENT).catch((e) => {
      showToast(`Failed to open Settings: ${errorMessage(e)}`, "error");
    });
    return;
  }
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
  document.getElementById("mcp-audit-filter-client")?.addEventListener("change", async (ev) => {
    store.mcpAuditFilterClient = (ev.target as HTMLSelectElement).value;
    await refreshMcpAppSettings();
    store.requestRender();
  });
  document.getElementById("mcp-audit-filter-vm")?.addEventListener("change", async (ev) => {
    store.mcpAuditFilterVm = (ev.target as HTMLSelectElement).value;
    await refreshMcpAppSettings();
    store.requestRender();
  });
  document.getElementById("host-webview-enabled")?.addEventListener("change", async (ev) => {
    const enabled = (ev.target as HTMLInputElement).checked;
    const profileId = store.hostWebViewSettings?.profileId ?? null;
    await applyHostWebViewSettings(
      enabled,
      profileId,
      enabled ? "Host Web Service enabled for the next launch." : "Host Web Service disabled for the next launch.",
    );
  });
  document.getElementById("hybrid-enabled")?.addEventListener("change", async (ev) => {
    if (store.hybridBusy) return;
    const enabled = (ev.target as HTMLInputElement).checked;
    store.hybridBusy = true;
    store.requestRender();
    try {
      store.hybridPolicy = await invoke<HybridPolicyView>("set_hybrid_enabled", { enabled });
      store.hybridPolicyError = null;
      await emit("hybrid-policy-changed", {});
      showToast(
        enabled
          ? "Hybrid Applications enabled for the next launch."
          : "Hybrid Applications disabled for the next launch.",
        "success",
        2500,
      );
    } catch (err) {
      showToast(`Could not update Hybrid Applications setting: ${errorMessage(err)}`, "error", 6000);
    } finally {
      store.hybridBusy = false;
      store.requestRender();
    }
  });
  document.getElementById("host-webview-profile-mode")?.addEventListener("change", async (ev) => {
    const settings = store.hostWebViewSettings;
    if (!settings) return;
    const mode = (ev.target as HTMLSelectElement).value;
    const nextProfileId = mode === "persistent" ? (settings.profileId || "default") : null;
    await applyHostWebViewSettings(
      settings.enabled,
      nextProfileId,
      nextProfileId
        ? `Using persistent profile "${nextProfileId}".`
        : "Using ephemeral browser data (forget on quit).",
    );
  });
  const profileInput = document.getElementById("host-webview-profile-id") as HTMLInputElement | null;
  profileInput?.addEventListener("input", (ev) => {
    store.hostWebViewProfileDraft = (ev.target as HTMLInputElement).value;
  });
  profileInput?.addEventListener("keydown", (ev) => {
    if (ev.key === "Enter") {
      ev.preventDefault();
      void saveHostWebViewProfileIdFromInput();
    }
  });
}

async function showPairedTokenOnceModal(
  pair: McpPairResult,
  bridgeHint: string,
  title: string,
  opener?: HTMLElement,
): Promise<void> {
  const snippet = buildMcpClientConfigSnippet(bridgeHint);
  await openModal<void>({
    id: "mcp-token-reveal-modal",
    title,
    cancelValue: undefined,
    opener,
    busy: () => null,
    body: `
      <p>Copy this pairing token now. For security, SheepStation stores only its SHA-256 hash and cannot display it again.</p>
      <div class="form-group">
        <span class="form-label">Pairing token for ${escapeHtml(pair.client.name)}</span>
        <pre class="mcp-code-block" id="mcp-revealed-token">${escapeHtml(pair.token)}</pre>
        <button type="button" class="btn btn-secondary btn-sm" data-mcp-copy="token">Copy Token</button>
      </div>
      <div class="form-group">
        <span class="form-label">Client configuration snippet (Claude Desktop, Cursor, or Codex)</span>
        <pre class="mcp-code-block" id="mcp-revealed-snippet">${escapeHtml(snippet)}</pre>
        <button type="button" class="btn btn-secondary btn-sm" data-mcp-copy="snippet">Copy Config JSON</button>
      </div>
      <div class="modal-panel__actions">
        <button type="button" class="btn btn-primary" data-modal="done">Done</button>
      </div>`,
    wire: (shell) => {
      shell.query<HTMLElement>('[data-mcp-copy="token"]')?.addEventListener("click", () => {
        void navigator.clipboard?.writeText(pair.token).then(() => showToast("Token copied", "success", 2000));
      });
      shell.query<HTMLElement>('[data-mcp-copy="snippet"]')?.addEventListener("click", () => {
        void navigator.clipboard?.writeText(snippet).then(() => showToast("Config JSON copied", "success", 2000));
      });
      return wireModalChoice(shell, "done", undefined);
    },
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

    case "mcp-pair-client": {
      const name = await askText({
        id: "mcp-pair-client-modal",
        title: "Pair New MCP Client",
        body: "<p>Give this client a recognizable name such as Claude Desktop, Cursor, or Codex.</p>",
        label: "Client name",
        inputAttrs: 'placeholder="Claude Desktop"',
        confirmLabel: "Pair Client",
        opener: target,
        busy: () => null,
        validate: (v) => v.trim().length > 0 ? null : "Enter a name for this client.",
      });
      if (!name) return true;
      try {
        const pair = await invoke<McpPairResult>("mcp_pair_client", { name: name.trim() });
        await refreshMcpAppSettings();
        store.requestRender();
        const bridge = store.mcpStatus?.bridgeBinaryHint ?? "/Applications/SheepStation.app/Contents/MacOS/mcp-stdio-bridge";
        await showPairedTokenOnceModal(pair, bridge, "Client Paired", target);
      } catch (err) {
        showToast(`Could not pair client: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "mcp-rotate-token": {
      const clientId = target.dataset.clientId;
      if (!clientId) return true;
      const confirmed = await askConfirm({
        id: "mcp-rotate-token-modal",
        title: "Rotate Client Token?",
        body: "<p>This immediately disconnects any live session using the old token and issues a new token.</p>",
        confirmLabel: "Rotate Token",
        opener: target,
        busy: () => null,
      });
      if (!confirmed) return true;
      try {
        const pair = await invoke<McpPairResult>("mcp_rotate_client_token", { clientId });
        await refreshMcpAppSettings();
        store.requestRender();
        const bridge = store.mcpStatus?.bridgeBinaryHint ?? "/Applications/SheepStation.app/Contents/MacOS/mcp-stdio-bridge";
        await showPairedTokenOnceModal(pair, bridge, "Token Rotated", target);
      } catch (err) {
        showToast(`Could not rotate token: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "mcp-revoke-client": {
      const clientId = target.dataset.clientId;
      if (!clientId) return true;
      try {
        await invoke("mcp_revoke_client", { clientId });
        await emit("mcp-settings-changed", {});
        await refreshMcpAppSettings();
        store.requestRender();
        showToast("Client revoked", "success", 2500);
      } catch (err) {
        showToast(`Could not revoke client: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "mcp-revoke-all": {
      const confirmed = await askConfirm({
        id: "mcp-revoke-all-modal",
        title: "Revoke All Paired Clients?",
        body: "<p>Every paired client token and saved permission is deleted, and active connections close immediately.</p>",
        confirmLabel: "Revoke All",
        destructive: true,
        opener: target,
        busy: () => null,
      });
      if (!confirmed) return true;
      try {
        await invoke("mcp_revoke_all_clients");
        await emit("mcp-settings-changed", {});
        await refreshMcpAppSettings();
        store.requestRender();
        showToast("All paired clients revoked", "success", 2500);
      } catch (err) {
        showToast(`Could not revoke clients: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "mcp-revoke-grant": {
      const clientId = target.dataset.clientId;
      const vmId = target.dataset.vmId;
      const capability = target.dataset.capability;
      if (!clientId || !vmId || !capability) return true;
      try {
        await invoke("mcp_revoke_client_grant", { clientId, vmId, capability });
        await refreshMcpAppSettings();
        store.requestRender();
        showToast("Saved permission revoked", "success", 2000);
      } catch (err) {
        showToast(`Could not revoke permission: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "mcp-refresh-audit":
      await refreshMcpAppSettings();
      store.requestRender();
      return true;

    case "mcp-clear-audit": {
      const confirmed = await askConfirm({
        id: "mcp-clear-audit-modal",
        title: "Clear MCP Audit Log?",
        body: "<p>Removes all saved MCP audit records from disk.</p>",
        confirmLabel: "Clear Log",
        destructive: true,
        opener: target,
        busy: () => null,
      });
      if (!confirmed) return true;
      try {
        await invoke("mcp_clear_audit");
        await refreshMcpAppSettings();
        store.requestRender();
        showToast("Audit log cleared", "success", 2000);
      } catch (err) {
        showToast(`Could not clear audit log: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "mcp-export-audit": {
      try {
        const exported = await invoke<boolean>("mcp_export_audit", {
          clientId: store.mcpAuditFilterClient || null,
          vmId: store.mcpAuditFilterVm || null,
        });
        if (exported) showToast("Audit log exported", "success", 2500);
      } catch (err) {
        showToast(`Could not export audit log: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "host-webview-refresh":
      if (store.hostWebViewBusy) return true;
      await refreshHostWebViewAppSettings();
      store.requestRender();
      return true;

    case "host-webview-save-profile":
      await saveHostWebViewProfileIdFromInput();
      return true;

    case "host-webview-clear-profile": {
      const settings = store.hostWebViewSettings;
      const profileId = settings?.profileId ?? null;
      if (!settings || !settings.helperFound || !profileId || store.hostWebViewBusy) return true;
      const draft = store.hostWebViewProfileDraft;
      const draftDiffers = draft !== null && draft.trim() !== profileId;
      const confirmed = await askConfirm({
        id: "host-webview-clear-profile-modal",
        title: "Clear Saved Browser Data?",
        body: `<p>Deletes all saved cookies, cache, and website data for profile <code>${escapeHtml(profileId)}</code>.</p>${
          draftDiffers
            ? '<p class="ss-text-muted">Note: your unsaved profile ID draft is preserved; this clears the saved profile above.</p>'
            : ""
        }`,
        confirmLabel: "Clear Browser Data",
        destructive: true,
        opener: target,
        busy: () => null,
      });
      if (!confirmed) return true;
      if (store.hostWebViewBusy) return true;
      store.hostWebViewBusy = true;
      store.hostWebViewStatusMessage = null;
      store.hostWebViewStatusKind = null;
      store.requestRender();
      try {
        store.hostWebViewSettings = await invoke<HostWebViewSettingsView>("clear_host_webview_profile", {
          profileId,
        });
        store.hostWebViewError = null;
        store.hostWebViewStatusMessage = `Cleared saved browser data for profile "${profileId}".`;
        store.hostWebViewStatusKind = "success";
        showToast("Saved browser data cleared", "success", 2500);
      } catch (err) {
        const msg = errorMessage(err);
        store.hostWebViewStatusMessage = msg;
        store.hostWebViewStatusKind = "error";
        showToast(`Could not clear saved browser data: ${msg}`, "error", 6000);
      } finally {
        store.hostWebViewBusy = false;
        store.requestRender();
      }
      return true;
    }

    case "hybrid-refresh-policy":
      await refreshHybridAppSettings();
      store.requestRender();
      return true;

    case "hybrid-toggle-kill-switch": {
      const active = target.dataset.nextState === "on";
      try {
        store.hybridPolicy = await invoke<HybridPolicyView>("set_hybrid_kill_switch", { active });
        store.hybridPolicyError = null;
        await emit("hybrid-policy-changed", {});
        store.requestRender();
        showToast(active ? "Hybrid kill-switch enabled" : "Hybrid kill-switch disabled", "success", 2500);
      } catch (err) {
        showToast(`Could not update kill-switch: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "hybrid-revoke-entry": {
      const packageDigest = target.dataset.digest;
      if (!packageDigest) return true;
      try {
        store.hybridPolicy = await invoke<HybridPolicyView>("revoke_hybrid_entry", { packageDigest });
        store.hybridPolicyError = null;
        await emit("hybrid-policy-changed", {});
        store.requestRender();
        showToast("Package revoked", "success", 2500);
      } catch (err) {
        showToast(`Could not revoke package: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "hybrid-remove-entry": {
      const packageDigest = target.dataset.digest;
      if (!packageDigest) return true;
      try {
        store.hybridPolicy = await invoke<HybridPolicyView>("remove_hybrid_entry", { packageDigest });
        store.hybridPolicyError = null;
        await emit("hybrid-policy-changed", {});
        store.requestRender();
        showToast("Package entry removed", "success", 2500);
      } catch (err) {
        showToast(`Could not remove package entry: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "hybrid-revoke-publisher": {
      const revTarget = target.dataset.target;
      if (!revTarget) return true;
      try {
        store.hybridPolicy = await invoke<HybridPolicyView>("revoke_hybrid_publisher", { target: revTarget });
        store.hybridPolicyError = null;
        await emit("hybrid-policy-changed", {});
        store.requestRender();
        showToast("Publisher revoked", "success", 2500);
      } catch (err) {
        showToast(`Could not revoke publisher: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    case "hybrid-unrevoke-publisher": {
      const revTarget = target.dataset.target;
      if (!revTarget) return true;
      try {
        store.hybridPolicy = await invoke<HybridPolicyView>("unrevoke_hybrid_publisher", { target: revTarget });
        store.hybridPolicyError = null;
        await emit("hybrid-policy-changed", {});
        store.requestRender();
        showToast("Publisher unrevoked", "success", 2500);
      } catch (err) {
        showToast(`Could not unrevoke publisher: ${errorMessage(err)}`, "error", 6000);
      }
      return true;
    }

    default:
      return false;
  }
}
