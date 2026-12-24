import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { getCurrentWindow } from "@tauri-apps/api/window";
import { WebviewWindow } from "@tauri-apps/api/webviewWindow";
import { refreshGuestToolsStatus } from "../library/media-modals.ts";
import { openConsoleWindow, syncSdl3ChromeForVm } from "../sdl3-console/console-controller.ts";
import { errorCode, errorMessage } from "../shared/command-error.ts";
import { explainStartError, startErrorBanner, startErrorDialog } from "../shared/action-errors.ts";
import { askConfirm } from "../shared/ask.ts";
import { escapeHtml } from "../shared/escape.ts";
import { formatGiB } from "../shared/format.ts";
import {
  invokeIpc,
  type ImportPlan,
  type RomInfo,
  type SystemDiskPreformatCheck,
  type TargetSupport,
} from "../shared/ipc-types.ts";
import { nativeNvramRequestValue } from "../shared/native-nvram-choice.ts";
import { pickFile } from "../shared/pick-file.ts";
import { replaceCapacitySummary } from "../shared/system-disk-size.ts";
import { errorsDismissed } from "../shared/error-modal.ts";
import { showToast } from "../shared/toast.ts";
import { DEFAULT_WIZARD_TARGET, isWizardTargetReselect, wizardHasProgress } from "../shared/wizard-progress.ts";
import { setupCanRevisit, setupStepMove } from "../shared/wizard-chrome.ts";
import { offersUnclassic, wantsUnclassic, type Kit } from "../shared/wizard-unclassic.ts";
import { store } from "../state/app-store.ts";
import { refreshLaunchTimes } from "../state/ui-helpers.ts";
import { wizardValidationIsStale, type WizardValidationKey } from "./validation-staleness.ts";

export async function openSetupAssistant(): Promise<void> {
  const existing = await WebviewWindow.getByLabel("setup-assistant");
  if (existing) {
    await existing.show();
    await existing.setFocus();
    return;
  }
  const win = new WebviewWindow("setup-assistant", {
    url: "index.html?assistant=1",
    title: "New Mac Setup Assistant",
    width: 600,
    height: 660,
    minWidth: 560,
    minHeight: 540,
    resizable: true,
    center: true,
  });
  void win.once("tauri://error", (event) => showToast(`Could not open setup: ${errorMessage(event.payload)}`, "error"));
}

export async function openMacList(vmId?: string): Promise<void> {
  let library = await WebviewWindow.getByLabel("main");
  if (!library) {
    library = new WebviewWindow("main", {
      url: `index.html${vmId ? `?selected=${encodeURIComponent(vmId)}` : ""}`,
      title: "SheepStation",
      width: 560,
      height: 440,
      minWidth: 520,
      minHeight: 320,
    });
  } else {
    await library.show();
    await library.setFocus();
  }
}

export async function finishSetupAssistant(vmId?: string): Promise<void> {
  if (!store.isAssistantWindow) {
    store.currentView = "library";
    store.requestRender();
    return;
  }
  await openMacList(vmId);
  await emit("vm-updated", { id: vmId, created: Boolean(vmId), setupError: store.errorBanner });
  store.assistantCloseAuthorized = true;
  await getCurrentWindow().destroy();
}

export async function recheckSystemDiskCapacity(): Promise<void> {
  const gib = store.wizardState.systemDiskGiB;
  store.wizardState.systemDiskSizeError = "";
  store.requestRender();
  try {
    const summary = await invoke<string>("check_native_system_disk_capacity", { gib });
    if (store.wizardState.systemDiskGiB !== gib) return;
    store.wizardState.mediaDetail = replaceCapacitySummary(store.wizardState.mediaDetail, summary);
  } catch (err) {
    if (store.wizardState.systemDiskGiB !== gib) return;
    store.wizardState.systemDiskSizeError = errorMessage(err);
  }
  store.requestRender();
}

/** The inputs a media check was asked about, read again when its answer arrives. */
function wizardValidationKey(path: string): WizardValidationKey {
  return {
    machineTarget: store.wizardState.machineTarget,
    targetDiskMode: store.wizardState.targetDiskMode,
    path,
    romOverride: store.wizardState.romOverride ? store.wizardState.romPath : null,
  };
}

export async function validateNewWorldMedia(path: string): Promise<void> {
  const romOverride = store.wizardState.romOverride ? store.wizardState.romPath : null;
  const asked = wizardValidationKey(path);
  store.wizardState.mediaReady = null;
  store.wizardState.mediaDetail = "Checking media and launch prerequisites…";
  store.requestRender();
  try {
    const detail = await invoke<string>("preflight_newworld_media", {
      path,
      romOverride,
      systemDiskGib: Math.min(...store.nativeSystemDiskChoices),
    });
    if (
      store.wizardState.machineTarget !== "newworld"
      || wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.diskPath))
    ) return;
    store.wizardState.mediaDetail = detail;
    store.wizardState.mediaReady = true;
    void recheckSystemDiskCapacity();
    store.wizardState.preformatReady = null;
    void invoke<SystemDiskPreformatCheck>("check_system_disk_preformat", { path })
      .then((check) => {
        if (store.wizardState.diskPath !== path) return;
        store.wizardState.preformatReady = check.ready;
        store.requestRender();
      })
      .catch(() => {
        if (store.wizardState.diskPath === path) store.wizardState.preformatReady = false;
      });
  } catch (err) {
    if (
      store.wizardState.machineTarget !== "newworld"
      || wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.diskPath))
    ) return;
    store.wizardState.mediaReady = false;
    store.wizardState.mediaDetail = errorMessage(err);
  }
  store.requestRender();
}

export async function validateNewWorldSystemDisk(path: string): Promise<void> {
  const romOverride = store.wizardState.romOverride ? store.wizardState.romPath : null;
  const asked = wizardValidationKey(path);
  store.wizardState.mediaReady = null;
  store.wizardState.importPlan = null;
  store.wizardState.mediaDetail = "Inspecting the system disk and host capacity…";
  store.requestRender();
  try {
    const plan = await invoke<ImportPlan>("preflight_newworld_system_disk", { path, romOverride });
    if (
      store.wizardState.machineTarget !== "newworld"
      || wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.targetDiskPath))
    ) return;
    store.wizardState.importPlan = plan;
    store.wizardState.mediaReady = plan.canCompleteSafely;
    store.wizardState.mediaDetail = plan.canCompleteSafely
      ? `Ready to import “${plan.volume}” into a managed copy. The original disk will never be attached or changed.`
      : `Import refused: ${formatGiB(plan.availableBytes)} is available, but the worst-case copy plus safety headroom requires ${formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes)}.`;
  } catch (err) {
    if (
      store.wizardState.machineTarget !== "newworld"
      || wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.targetDiskPath))
    ) return;
    store.wizardState.mediaReady = false;
    store.wizardState.mediaDetail = errorMessage(err);
  }
  store.requestRender();
}

export async function revalidateWizardBootMedia(): Promise<void> {
  if (store.wizardState.targetDiskMode === "existing" && store.wizardState.targetDiskPath) {
    await validateNewWorldSystemDisk(store.wizardState.targetDiskPath);
  } else if (store.wizardState.diskPath) {
    await validateNewWorldMedia(store.wizardState.diskPath);
  } else {
    store.wizardState.mediaReady = null;
  }
}

export async function confirmNewWorldImport(): Promise<boolean> {
  if (store.wizardState.machineTarget !== "newworld" || store.wizardState.targetDiskMode !== "existing") {
    return true;
  }
  const plan = store.wizardState.importPlan;
  if (!plan || !plan.canCompleteSafely) {
    // Say why nothing happened. Reaching Review without a usable plan should not be possible,
    // but when it was (a stale media check), both Create buttons were silently dead.
    store.wizardError = "Choose an existing system disk and wait for its check to pass before creating this Mac.";
    store.requestRender();
    return false;
  }
  return askConfirm({
    id: "newworld-import-confirm",
    title: `Import ${plan.diskName} as a Managed System Disk?`,
    confirmLabel: "Import",
    busy: () => store.storageBusy,
    body: `
      ${plan.requiresLargeConfirmation
        ? `<p><strong>This disk is 20 GiB or larger.</strong> Confirm that you intend to create
             this managed copy.</p>`
        : ""}
      <dl class="plan-figures">
        <dt>Volume</dt><dd>${escapeHtml(plan.volume)}</dd>
        <dt>Logical size</dt><dd>${escapeHtml(formatGiB(plan.logicalBytes))}</dd>
        <dt>Filesystem-reported allocation</dt><dd>${escapeHtml(formatGiB(plan.allocatedBytes))}</dd>
        <dt>Available host space</dt><dd>${escapeHtml(formatGiB(plan.availableBytes))}</dd>
        <dt>Worst-case full copy</dt><dd>${escapeHtml(formatGiB(plan.worstCaseAdditionalBytes))}</dd>
        <dt>Safety headroom</dt><dd>${escapeHtml(formatGiB(plan.safetyHeadroomBytes))}</dd>
      </dl>
      <p class="ss-text-muted">SheepStation prefers a copy-on-write clone. This authorizes a full
        copy if cloning is unavailable. The original remains untouched.</p>`,
  });
}

export async function refreshNewWorldSupport(): Promise<void> {
  store.wizardState.targetReady = null;
  store.wizardState.targetDetail = "Checking NewWorld support…";
  store.requestRender();
  try {
    const support = await invoke<TargetSupport>("get_target_support", { target: "newworld" });
    if (store.wizardState.machineTarget !== "newworld") return;
    store.wizardState.targetReady = support.available;
    store.wizardState.targetDetail = support.detail;
    if (!store.wizardState.romOverride) store.wizardState.romPath = support.romPath;
  } catch (err) {
    if (store.wizardState.machineTarget !== "newworld") return;
    store.wizardState.targetReady = false;
    store.wizardState.targetDetail = errorMessage(err);
  }
  store.requestRender();
}

export async function selectWizardTarget(machineTarget: "oldworld" | "newworld"): Promise<void> {
  if (isWizardTargetReselect(store.wizardState.machineTarget, store.wizardState.targetReady, machineTarget)) return;
  const w = store.wizardState;
  w.machineTarget = machineTarget;
  w.targetReady = machineTarget === "oldworld" ? true : null;
  w.targetDetail = machineTarget === "newworld" ? "Checking that this computer is ready for Mac OS 9.2.2…" : "";
  w.romPath = "";
  w.romOverride = false;
  w.romName = "";
  w.romStatus = "";
  w.diskPath = "";
  w.cdPath = "";
  w.mediaReady = null;
  w.mediaDetail = "";
  w.importPlan = null;
  w.diskMode = machineTarget === "newworld" ? "existing" : "create";
  w.targetDiskMode = machineTarget === "newworld" ? "create" : "none";
  w.targetDiskPath = "";
  w.osTarget = machineTarget === "newworld" ? "macos922" : "";
  w.ramMb = 256;
  w.screen = "win/800/600";
  store.requestRender();
  if (machineTarget === "newworld") {
    await refreshNewWorldSupport();
  }
}

export async function cancelWizard(): Promise<void> {
  if (store.wizardBusy) return;
  const hasProgress = wizardHasProgress(store.wizardStep, store.wizardState);
  if (hasProgress && !await askConfirm({
    id: "cancel-wizard-confirm",
    title: "Discard This Setup?",
    confirmLabel: "Discard",
    cancelLabel: "Keep Setting Up",
    destructive: true,
    busy: () => store.storageBusy,
    body: `
      <p>The choices you have made here will not be saved.</p>
      <p class="ss-text-muted">Nothing that already exists on your Mac is changed.</p>`,
  })) return;
  await finishSetupAssistant();
}

export async function handleWizardAction(action: string, target: HTMLElement): Promise<boolean> {
  const wizardState = store.wizardState;
  switch (action) {
    case "wizard":
      if (!store.isAssistantWindow) {
        await openSetupAssistant();
        return true;
      }
      if (store.assistantInitialized) {
        await getCurrentWindow().setFocus();
        return true;
      }
      store.assistantInitialized = true;
      store.currentView = "wizard";
      store.wizardStep = 0;
      store.wizardBusy = false;
      store.wizardError = "";
      store.resetWizardState();
      store.wizardState.kit = await invoke<Kit>("unclassic_availability").catch(() => "absent" as const);
      await selectWizardTarget(DEFAULT_WIZARD_TARGET);
      return true;

    case "target-system":
      await selectWizardTarget(target.dataset.target as "oldworld" | "newworld");
      return true;

    case "wizard-cancel":
      await cancelWizard();
      return true;

    case "wizard-next": {
      if (store.wizardBusy) return true;
      const name = document.getElementById("vm-name") as HTMLInputElement | null;
      const ram = document.getElementById("ram-select") as HTMLSelectElement | null;
      if (name) wizardState.vmName = name.value.trim();
      if (ram) wizardState.ramMb = Number(ram.value);
      if (store.wizardStep === 4 && !wizardState.vmName) return true;
      const next = setupStepMove(
        wizardState.machineTarget === "oldworld",
        store.wizardStep,
        1,
        offersUnclassic(wizardState),
      );
      if (next !== null) {
        store.wizardStep = next;
        store.wizardError = "";
        store.focusWizardHeading = true;
        store.requestRender();
      }
      return true;
    }

    case "wizard-goto": {
      const step = Number(target.dataset.step);
      if (!store.wizardBusy && setupCanRevisit(
        wizardState.machineTarget === "oldworld",
        store.wizardStep,
        step,
        offersUnclassic(wizardState),
      )) {
        store.wizardStep = step;
        store.wizardError = "";
        store.focusWizardHeading = true;
        store.requestRender();
      }
      return true;
    }

    case "wizard-back": {
      if (store.wizardBusy) return true;
      const name = document.getElementById("vm-name") as HTMLInputElement | null;
      if (name) wizardState.vmName = name.value;
      const previous = setupStepMove(
        wizardState.machineTarget === "oldworld",
        store.wizardStep,
        -1,
        offersUnclassic(wizardState),
      );
      if (previous !== null) {
        store.wizardStep = previous;
        store.wizardError = "";
        store.focusWizardHeading = true;
        store.requestRender();
      }
      return true;
    }

    case "pick-rom-override": {
      const path = await pickFile("Select a New World ROM", [
        { name: "ROM Files", extensions: ["rom", "bin", "img", "ROM", ""] },
      ]);
      if (path) {
        wizardState.romPath = path;
        wizardState.romOverride = true;
        wizardState.mediaReady = null;
        wizardState.importPlan = null;
        wizardState.romStatus = "";
        wizardState.romName = "";
        store.requestRender();
        try {
          const info = await invoke<RomInfo>("verify_rom", { path });
          if (wizardState.romPath !== path) return true;
          wizardState.romStatus = info.status as typeof wizardState.romStatus;
          wizardState.romName = info.name;
        } catch (err) {
          if (wizardState.romPath !== path) return true;
          wizardState.romStatus = "error";
          showToast(`Could not read that ROM: ${errorMessage(err)}`, "error");
        }
        await revalidateWizardBootMedia();
        store.requestRender();
      }
      return true;
    }

    case "clear-rom-override":
      wizardState.romOverride = false;
      wizardState.romPath = "";
      await revalidateWizardBootMedia();
      store.requestRender();
      return true;

    case "pick-rom": {
      const path = await pickFile("Select ROM File", [
        { name: "ROM Files", extensions: ["rom", "bin", "img", "ROM", ""] },
      ]);
      if (path) {
        wizardState.romPath = path;
        try {
          const info = await invoke<RomInfo>("verify_rom", { path });
          if (wizardState.romPath !== path) return true;
          wizardState.romStatus = info.status as "" | "verified" | "accepted" | "error";
          wizardState.romName = info.name;
        } catch {
          if (wizardState.romPath !== path) return true;
          wizardState.romStatus = "accepted";
        }
        store.requestRender();
      }
      return true;
    }

    case "force-accept-rom":
      wizardState.romStatus = "accepted";
      store.requestRender();
      return true;

    case "pick-disk": {
      const newWorld = wizardState.machineTarget === "newworld";
      const path = await pickFile(newWorld ? "Select New World Boot Media" : "Select Disk Image", [
        {
          name: newWorld ? "Classic Mac Boot Media" : "Disk Images",
          extensions: newWorld
            ? ["iso", "toast", "cdr", "dmg"]
            : ["dsk", "img", "hfv", "image"],
        },
      ]);
      if (path) {
        wizardState.diskPath = path;
        if (wizardState.machineTarget === "newworld") {
          await validateNewWorldMedia(path);
        } else {
          store.requestRender();
        }
      }
      return true;
    }

    case "pick-cd": {
      const path = await pickFile("Select CD Image", [
        { name: "CD Images", extensions: ["iso", "toast", "cdr", "dmg"] },
      ]);
      if (path) {
        wizardState.cdPath = path;
        store.requestRender();
      }
      return true;
    }

    case "disk-mode":
      wizardState.diskMode = target.dataset.mode as "create" | "existing";
      store.requestRender();
      return true;

    case "disk-size":
      wizardState.diskSizeGb = parseFloat(target.dataset.size || "2");
      store.requestRender();
      return true;

    case "target-disk-mode":
      wizardState.targetDiskMode = target.dataset.mode as "none" | "create" | "existing";
      wizardState.mediaReady = null;
      wizardState.mediaDetail = "";
      wizardState.importPlan = null;
      if (wizardState.targetDiskMode === "create" && wizardState.diskPath) {
        void validateNewWorldMedia(wizardState.diskPath);
      } else if (wizardState.targetDiskMode === "existing" && wizardState.targetDiskPath) {
        void validateNewWorldSystemDisk(wizardState.targetDiskPath);
      }
      store.requestRender();
      return true;

    case "pick-target-disk": {
      const path = await pickFile("Select Target Disk Image", [
        { name: "Disk Images", extensions: ["dsk", "img", "hfv", "image"] },
      ]);
      if (path) {
        wizardState.targetDiskPath = path;
        if (wizardState.machineTarget === "newworld") {
          await validateNewWorldSystemDisk(path);
        } else {
          store.requestRender();
        }
      }
      return true;
    }

    case "wizard-create-only":
    case "wizard-create": {
      const startAfterCreate = action === "wizard-create";
      if (store.wizardBusy) return true;
      if (!await confirmNewWorldImport()) return true;
      const nameInput = document.getElementById("vm-name") as HTMLInputElement | null;
      const ramSelect = document.getElementById("ram-select") as HTMLSelectElement | null;
      if (nameInput) wizardState.vmName = nameInput.value;
      if (ramSelect) wizardState.ramMb = parseInt(ramSelect.value);

      store.wizardBusy = true;
      store.wizardError = "";
      store.pendingFocusSelector = "#wizard-create-status";
      store.requestRender();
      try {
        const vm = await invokeIpc("create_vm", {
          request: {
            name: wizardState.vmName,
            romPath: wizardState.romPath,
            osTarget: wizardState.osTarget,
            romOverride: wizardState.romOverride ? wizardState.romPath : "",
            machineTarget: wizardState.machineTarget,
            ramMb: wizardState.ramMb,
            diskMode: wizardState.diskMode,
            diskSizeGb: wizardState.diskSizeGb,
            diskPath: wizardState.diskPath,
            cdPath: wizardState.cdPath,
            screen: wizardState.screen,
            targetDiskMode: wizardState.targetDiskMode,
            targetDiskSizeGb: wizardState.targetDiskSizeGb,
            targetDiskPath: wizardState.targetDiskPath,
            storageTopology: wizardState.machineTarget === "newworld" ? "native-separate-v1" : "",
            confirmedFullCopy: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "existing",
            systemDiskGib: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "create" ? wizardState.systemDiskGiB : null,
            installUnclassic: wantsUnclassic(wizardState),
            nativeNvram: nativeNvramRequestValue(wizardState, wizardState.nativeNvram),
          },
        });
        store.vms = await store.hooks.loadVms();

        if (startAfterCreate) {
          try {
            await invokeIpc("launch_vm", { id: vm.id, envVars: null });
            store.vms = await store.hooks.loadVms();
            await emit("vm-updated", { id: vm.id });
            store.runningVmIds.add(vm.id);
            await refreshLaunchTimes();
            void refreshGuestToolsStatus(vm.id, false);
            void syncSdl3ChromeForVm(vm.id, true);
            await openConsoleWindow(vm.id);
            store.errorBanner = null;
            store.errorBannerVmId = null;
          } catch (err) {
            console.error("Created the Mac but failed to launch:", err);
            store.selectedVmId = vm.id;
            store.emulatorUnavailable = errorCode(err) === "emulator_unavailable"
              || errorMessage(err).includes("SheepShaver binary");
            const explained = explainStartError(err);
            store.errorBanner = startErrorBanner("The Mac was created, but it could not start.", explained);
            store.errorBannerVmId = vm.id;
            store.pendingFocusSelector = "#launch-recovery";
            showToast(startErrorDialog("Mac created, but start failed.", explained, false), "error", 15000);
            // finishSetupAssistant destroys this window, and the dialog above lives in it. Hold
            // the window until the explanation has been read; the Library banner alone is lost
            // when the Library window is only being created now and is not listening yet.
            // wizardBusy stays set meanwhile so Create cannot run a second time.
            if (store.isAssistantWindow) await errorsDismissed();
          }
        }

        store.wizardBusy = false;
        await finishSetupAssistant(vm.id);
      } catch (err) {
        console.error("Failed to create this Mac:", err);
        store.wizardBusy = false;
        store.wizardError = errorMessage(err);
        store.pendingFocusSelector = "#wizard-error";
        store.requestRender();
      }
      return true;
    }

    default:
      return false;
  }
}
