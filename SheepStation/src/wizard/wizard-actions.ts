import { wantsOs93, os93Installer, os93SetupConflict } from "../shared/os93-setup.ts";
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
import { importRefusal } from "../shared/media-refusal.ts";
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
import {
  DEFAULT_WIZARD_CAPABILITY,
  DEFAULT_WIZARD_TARGET,
  isWizardExperienceReselect,
  wizardHasProgress,
} from "../shared/wizard-progress.ts";
import { EXPERIENCE_STEP, setupCanRevisit, setupStepMove } from "../shared/wizard-chrome.ts";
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
  const asked = wizardValidationKey(store.wizardState.diskPath);
  const stale = () => store.wizardState.systemDiskGiB !== gib ||
    wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.diskPath));
  store.wizardState.systemDiskSizeError = "";
  store.requestRender();
  try {
    const summary = await invoke<string>("check_native_system_disk_capacity", { gib });
    if (stale()) return;
    store.wizardState.mediaDetail = replaceCapacitySummary(store.wizardState.mediaDetail, summary);
  } catch (err) {
    if (stale()) return;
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
        if (wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.diskPath))) return;
        store.wizardState.preformatReady = check.ready;
        store.requestRender();
      })
      .catch(() => {
        if (wizardValidationIsStale(asked, wizardValidationKey(store.wizardState.diskPath))) return;
        store.wizardState.preformatReady = false;
        store.requestRender();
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
      ? `“${plan.volume}” is ready to copy into your new Mac. Your original file is never used or changed.`
      : importRefusal(plan);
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
  } else if (store.wizardState.targetDiskMode === "create" && store.wizardState.diskPath) {
    await validateNewWorldMedia(store.wizardState.diskPath);
  } else {
    store.wizardState.mediaReady = null;
    store.wizardState.mediaDetail = "";
    store.wizardState.importPlan = null;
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
    title: `Copy ${plan.diskName} into Your New Mac?`,
    confirmLabel: "Copy Disk",
    busy: () => store.storageBusy,
    body: `
      ${plan.requiresLargeConfirmation
        ? `<p><strong>This disk is 20 GiB or larger.</strong> Copying it can take a while and
             use a lot of space.</p>`
        : ""}
      <dl class="plan-figures">
        <dt>Volume</dt><dd>${escapeHtml(plan.volume)}</dd>
        <dt>Disk size</dt><dd>${escapeHtml(formatGiB(plan.logicalBytes))}</dd>
        <dt>Space the copy can need</dt><dd>${escapeHtml(formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes))}</dd>
        <dt>Free on this computer</dt><dd>${escapeHtml(formatGiB(plan.availableBytes))}</dd>
      </dl>
      <p class="ss-text-muted">If the original is on the same disk as your SheepStation library, the copy
        usually takes almost no extra space at first. Your original file is not changed.</p>`,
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

export async function selectWizardExperience(
  machineTarget: "oldworld" | "newworld",
  machineCapability: "faithful" | "enhanced" = machineTarget === "newworld" ? DEFAULT_WIZARD_CAPABILITY : "faithful",
): Promise<void> {
  const effectiveCapability: "faithful" | "enhanced" =
    machineTarget === "newworld" ? machineCapability : "faithful";
  const w = store.wizardState;
  if (isWizardExperienceReselect(w.machineTarget, w.machineCapability, w.targetReady, machineTarget, effectiveCapability)) {
    return;
  }
  if (w.machineTarget === "newworld" && machineTarget === "newworld") {
    w.machineCapability = effectiveCapability;
    if (effectiveCapability === "enhanced") {
      w.osTarget = "macos922";
    }
    store.requestRender();
    if (w.targetReady === null || w.targetReady === false) {
      await refreshNewWorldSupport();
    }
    return;
  }
  // Both architectures use the method chosen on the first page, but store it in different fields.
  const existing = w.machineTarget === "oldworld" ? w.diskMode === "existing" : w.targetDiskMode === "existing";
  w.machineTarget = machineTarget;
  w.machineCapability = effectiveCapability;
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
  w.diskMode = machineTarget === "newworld" || existing ? "existing" : "create";
  w.targetDiskMode = machineTarget === "newworld" ? (existing ? "existing" : "create") : "none";
  w.targetDiskPath = "";
  w.osTarget = machineTarget === "newworld" ? "macos922" : "";
  w.ramMb = 256;
  w.screen = "win/800/600";
  store.requestRender();
  if (machineTarget === "newworld") {
    await refreshNewWorldSupport();
  }
}

export async function selectWizardTarget(machineTarget: "oldworld" | "newworld"): Promise<void> {
  await selectWizardExperience(
    machineTarget,
    machineTarget === "newworld" ? DEFAULT_WIZARD_CAPABILITY : "faithful",
  );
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
  // A native dialog can outlive Back, a different disk method or the assistant itself.
  const selection = () => [wizardState.machineTarget, wizardState.machineCapability, wizardState.osTarget,
    wizardState.targetDiskMode, wizardState.diskMode].join("|");
  const whenOpened = selection();
  const stillSelected = () => wizardState === store.wizardState && whenOpened === selection();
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
      await selectWizardExperience(DEFAULT_WIZARD_TARGET, DEFAULT_WIZARD_CAPABILITY);
      return true;

    case "experience-tier": {
      const nextTarget = target.dataset.target === "oldworld" ? "oldworld" : "newworld";
      const nextCap = target.dataset.capability === "faithful" ? "faithful" : "enhanced";
      await selectWizardExperience(nextTarget, nextCap);
      return true;
    }

    case "target-system":
      await selectWizardTarget(target.dataset.target as "oldworld" | "newworld");
      return true;

    case "wizard-cancel":
      await cancelWizard();
      return true;

    case "wizard-next": {
      if (store.wizardBusy) return true;
      if (store.wizardStep === EXPERIENCE_STEP && wizardState.targetReady !== true) return true;
      const name = document.getElementById("vm-name") as HTMLInputElement | null;
      const ram = document.getElementById("ram-select") as HTMLSelectElement | null;
      if (name) wizardState.vmName = name.value.trim();
      if (ram) wizardState.ramMb = Number(ram.value);
      if (store.wizardStep === 2 && wantsOs93(wizardState) && !os93Installer(wizardState)) return true;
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
      if (path && stillSelected()) {
        wizardState.romPath = path;
        wizardState.romOverride = true;
        wizardState.mediaReady = null;
        wizardState.importPlan = null;
        wizardState.romStatus = "";
        wizardState.romName = "";
        store.requestRender();
        try {
          const info = await invoke<RomInfo>("verify_rom", { path });
          if (wizardState !== store.wizardState || wizardState.romPath !== path) return true;
          wizardState.romStatus = info.status as typeof wizardState.romStatus;
          wizardState.romName = info.name;
        } catch (err) {
          if (wizardState !== store.wizardState || wizardState.romPath !== path) return true;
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
      if (path && stillSelected()) {
        wizardState.romPath = path;
        try {
          const info = await invoke<RomInfo>("verify_rom", { path });
          if (wizardState !== store.wizardState || wizardState.romPath !== path) return true;
          wizardState.romStatus = info.status as "" | "verified" | "accepted" | "error";
          wizardState.romName = info.name;
        } catch {
          if (wizardState !== store.wizardState || wizardState.romPath !== path) return true;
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
      const path = await pickFile(newWorld ? "Choose Your Mac OS Installer" : "Select Disk Image", [
        {
          name: newWorld ? "Classic Mac Boot Media" : "Disk Images",
          extensions: newWorld
            ? ["iso", "toast", "cdr", "dmg"]
            : ["dsk", "img", "hfv", "image"],
        },
      ]);
      if (path && stillSelected()) {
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
      if (path && stillSelected()) {
        wizardState.cdPath = path;
        store.requestRender();
      }
      return true;
    }

    case "disk-size":
      wizardState.diskSizeGb = parseFloat(target.dataset.size || "2");
      store.requestRender();
      return true;

    case "target-disk-mode":
      if (target.dataset.mode !== "existing" && target.dataset.mode !== "create") return true;
      if (wizardState.machineTarget === "oldworld") {
        wizardState.diskMode = target.dataset.mode;
        store.requestRender();
        return true;
      }
      wizardState.targetDiskMode = target.dataset.mode;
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
      if (path && stillSelected()) {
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
      if (os93SetupConflict(wizardState)) {
        store.wizardError = os93SetupConflict(wizardState)!;
        store.requestRender();
        return true;
      }
      if (wantsOs93(wizardState) && !os93Installer(wizardState)) {
        store.wizardError = "Choose the universal Mac OS 9.2.2 CD before creating this Mac.";
        store.requestRender();
        return true;
      }
      const reviewedSelection = JSON.stringify(wizardState);
      if (!await confirmNewWorldImport()) return true;
      if (reviewedSelection !== JSON.stringify(wizardState)) {
        store.wizardError = "Setup changed while confirmation was open. Review your disk and CD choices, then try again.";
        store.requestRender();
        return true;
      }
      if (store.wizardBusy) return true;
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
            os93Installer: os93Installer(wizardState),
            name: wizardState.vmName,
            romPath: wizardState.romPath,
            osTarget: wizardState.osTarget,
            romOverride: wizardState.romOverride ? wizardState.romPath : "",
            machineTarget: wizardState.machineTarget,
            ramMb: wizardState.ramMb,
            diskMode: wizardState.diskMode,
            diskSizeGb: wizardState.diskSizeGb,
            diskPath: wizardState.diskPath,
            cdPath: wizardState.machineTarget === "newworld" ? "" : wizardState.cdPath,
            screen: wizardState.screen,
            targetDiskMode: wizardState.targetDiskMode,
            targetDiskSizeGb: wizardState.targetDiskSizeGb,
            targetDiskPath: wizardState.targetDiskPath,
            storageTopology: wizardState.machineTarget === "newworld" ? "native-separate-v1" : "",
            confirmedFullCopy: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "existing",
            systemDiskGib: wizardState.machineTarget === "newworld" && wizardState.targetDiskMode === "create" ? wizardState.systemDiskGiB : null,
            installUnclassic: wantsUnclassic(wizardState),
            nativeNvram: nativeNvramRequestValue(wizardState, wizardState.nativeNvram),
            machineCapability: wizardState.machineTarget === "newworld" && wizardState.osTarget !== "macos921"
              ? wizardState.machineCapability
              : null,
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
