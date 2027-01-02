import { invoke } from "@tauri-apps/api/core";
import { emit } from "@tauri-apps/api/event";
import { errorMessage } from "../shared/command-error.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import {
  invokeIpc,
  type UpgradeDiscPackageStatus,
  type UpgradeDiscStatus,
  type UpgradeInstallResult,
  type VmProfile,
} from "../shared/ipc-types.ts";
import { openModal } from "../shared/modal-shell.ts";
import { store } from "../state/app-store.ts";

export type UpgradeWizardStep = "welcome" | "readme" | "select" | "progress" | "done";
export type UpgradeWizardOutcome = "done" | "start" | "cancelled";

export const OS_CORE_PACKAGE_ID = "org.sheepstation.os";
export const NATIVE_RUST_APPS_CATEGORY = "native_rust_app";
export const CLASSIC_SHEEP_APPS_CATEGORY = "classic_sheep_app";
export const OS_CORE_CATEGORY = "os_core";

const WIZARD_STEPS: ReadonlyArray<{ id: UpgradeWizardStep; label: string }> = [
  { id: "welcome", label: "Welcome" },
  { id: "readme", label: "Read Me" },
  { id: "select", label: "Select Packages" },
  { id: "progress", label: "Install" },
  { id: "done", label: "Done" },
];

export interface UpgradeWizardPackageGroups {
  osCore: UpgradeDiscPackageStatus | null;
  nativeRustApps: UpgradeDiscPackageStatus[];
  classicSheepApps: UpgradeDiscPackageStatus[];
  otherPackages: UpgradeDiscPackageStatus[];
}

/** What an install of the current selection would do, checked on the Mac's own disk. */
export type UpgradePlan =
  | { state: "checking" }
  | { state: "ready"; notes: string[] }
  | { state: "refused"; reason: string };

export interface UpgradeWizardRenderModel {
  vm: Pick<VmProfile, "id" | "name">;
  status: UpgradeDiscStatus;
  step: UpgradeWizardStep;
  selectedPackageIds: ReadonlySet<string>;
  stageGuestTools: boolean;
  /** Only the select step shows it. */
  plan?: UpgradePlan;
  installError: string | null;
  installResult: UpgradeInstallResult | null;
}

export function isValidUpgradeDiscStatus(value: unknown): value is UpgradeDiscStatus {
  if (!value || typeof value !== "object") return false;
  const candidate = value as Partial<UpgradeDiscStatus>;
  return (
    typeof candidate.currentOsVersion === "string"
    && typeof candidate.alreadyUpgraded === "boolean"
    && typeof candidate.bundledAvailable === "boolean"
    && typeof candidate.eligible === "boolean"
    && Array.isArray(candidate.packages)
  );
}

export function upgradeWizardPackageGroups(
  packages: readonly UpgradeDiscPackageStatus[],
): UpgradeWizardPackageGroups {
  let osCore: UpgradeDiscPackageStatus | null = null;
  const nativeRustApps: UpgradeDiscPackageStatus[] = [];
  const classicSheepApps: UpgradeDiscPackageStatus[] = [];
  const otherPackages: UpgradeDiscPackageStatus[] = [];

  for (const pkg of packages) {
    if (!osCore && (pkg.category === OS_CORE_CATEGORY || pkg.packageId === OS_CORE_PACKAGE_ID)) {
      osCore = pkg;
    } else if (pkg.category === NATIVE_RUST_APPS_CATEGORY) {
      nativeRustApps.push(pkg);
    } else if (pkg.category === CLASSIC_SHEEP_APPS_CATEGORY) {
      classicSheepApps.push(pkg);
    } else if (pkg.packageId !== OS_CORE_PACKAGE_ID) {
      otherPackages.push(pkg);
    }
  }

  return { osCore, nativeRustApps, classicSheepApps, otherPackages };
}

export function defaultSelectedPackageIds(status: UpgradeDiscStatus): string[] {
  const ids: string[] = [];
  for (const pkg of status.packages) {
    if (
      pkg.category === OS_CORE_CATEGORY
      || pkg.packageId === OS_CORE_PACKAGE_ID
      || pkg.defaultSelected
      // An app that is already there is kept up to date.
      || pkg.installed
    ) {
      if (!ids.includes(pkg.packageId)) ids.push(pkg.packageId);
    }
  }
  return ids;
}

export function clearUpgradeDiscStatusCache(macId?: string): void {
  if (macId) {
    store.upgradeDiscStatusByVm.delete(macId);
    store.upgradeDiscStatusSeq.delete(macId);
  } else {
    store.upgradeDiscStatusByVm.clear();
    store.upgradeDiscStatusSeq.clear();
  }
}

export async function refreshUpgradeDiscStatus(
  macId: string,
  rerender = true,
): Promise<UpgradeDiscStatus | null> {
  if (!macId) return null;
  const seq = (store.upgradeDiscStatusSeq.get(macId) ?? 0) + 1;
  store.upgradeDiscStatusSeq.set(macId, seq);
  try {
    const raw = await invoke<unknown>("get_upgrade_disc_status", { id: macId });
    if (store.upgradeDiscStatusSeq.get(macId) !== seq) {
      return store.upgradeDiscStatusByVm.get(macId) ?? null;
    }
    if (!isValidUpgradeDiscStatus(raw)) {
      return store.upgradeDiscStatusByVm.get(macId) ?? null;
    }
    const prev = store.upgradeDiscStatusByVm.get(macId);
    store.upgradeDiscStatusByVm.set(macId, raw);
    if (JSON.stringify(prev) !== JSON.stringify(raw) && store.runningVmIds.has(macId)) {
      void import("../sdl3-console/console-controller.ts").then(({ syncSdl3WindowTitleForVm, syncSdl3ChromeForVm }) => {
        void syncSdl3WindowTitleForVm(macId);
        void syncSdl3ChromeForVm(macId);
      });
    }
    if (
      rerender
      && !store.isInspectorWindow
      && !store.isAssistantWindow
      && !store.isSettingsWindow
      && store.currentView === "library"
      && JSON.stringify(prev) !== JSON.stringify(raw)
    ) {
      store.requestRender();
    }
    return raw;
  } catch {
    return store.upgradeDiscStatusByVm.get(macId) ?? null;
  }
}

export async function refreshAllUpgradeDiscStatuses(
  profiles: readonly Pick<VmProfile, "id">[],
): Promise<void> {
  const validIds = new Set(profiles.map((profile) => profile.id));
  for (const cachedId of [...store.upgradeDiscStatusByVm.keys()]) {
    if (!validIds.has(cachedId)) {
      clearUpgradeDiscStatusCache(cachedId);
    }
  }
  await Promise.all(profiles.map((profile) => refreshUpgradeDiscStatus(profile.id, true)));
}

function renderStepBar(activeStep: UpgradeWizardStep): string {
  const activeIdx = WIZARD_STEPS.findIndex((s) => s.id === activeStep);
  const items = WIZARD_STEPS.map((entry, idx) => {
    const stateClass = idx < activeIdx
      ? "upgrade-wizard__step--done"
      : idx === activeIdx
        ? "upgrade-wizard__step--active"
        : "";
    return `<li class="upgrade-wizard__step ${stateClass}"${idx === activeIdx ? ' aria-current="step"' : ""}>
      <span class="upgrade-wizard__step-num">${idx + 1}</span>
      <span>${escapeHtml(entry.label)}</span>
    </li>`;
  }).join("");
  return `<ol class="upgrade-wizard__steps" aria-label="Installer steps">${items}</ol>`;
}

function renderPackageCheckbox(
  pkg: UpgradeDiscPackageStatus,
  checked: boolean,
  options: { required?: boolean; note?: string } = {},
): string {
  const inputId = `upgrade-pkg-${pkg.packageId.replace(/[^a-zA-Z0-9_-]/g, "-")}`;
  const isDisabled = Boolean(options.required);
  let installedNote = "";
  if (pkg.installed && !options.required) {
    installedNote = pkg.installedVersion === pkg.version
      ? " (already installed)"
      : ` (v${pkg.installedVersion} is installed)`;
  }
  return `
    <label class="upgrade-wizard__pkg" for="${escapeAttr(inputId)}">
      <input type="checkbox"
             id="${escapeAttr(inputId)}"
             data-upgrade-package="${escapeAttr(pkg.packageId)}"
             ${checked ? "checked" : ""}
             ${isDisabled ? "disabled" : ""} />
      <span class="upgrade-wizard__pkg-body">
        <span class="upgrade-wizard__pkg-title">
          <strong>${escapeHtml(pkg.title)}</strong>
          <span class="upgrade-wizard__pkg-version">v${escapeHtml(pkg.version)}${options.required ? " (Required)" : ""}${escapeHtml(installedNote)}</span>
        </span>
        <span class="upgrade-wizard__pkg-desc">${escapeHtml(pkg.description)}</span>
        ${options.note ? `<span class="upgrade-wizard__pkg-note">${escapeHtml(options.note)}</span>` : ""}
      </span>
    </label>`;
}

function noteList(notes: readonly string[]): string {
  return `<ul>${notes.map((note) => `<li>${escapeHtml(note)}</li>`).join("")}</ul>`;
}

/** The upgrade runs once, so what it would leave out has to be known before Install. */
export function renderUpgradePlan(plan: UpgradePlan, macName: string): string {
  if (plan.state === "checking") {
    return `<p class="ss-text-muted">Checking the disk of ${escapeHtml(macName)}…</p>`;
  }
  if (plan.state === "refused") {
    return `<p class="modal-panel__error" role="alert">${escapeHtml(plan.reason)}</p>
    <p class="ss-text-muted">To check again, change the selection, or choose Back and then Continue.</p>`;
  }
  if (plan.notes.length === 0) {
    return `<p class="ss-text-muted">The disk of ${escapeHtml(macName)} is checked. Everything you select can be installed.</p>`;
  }
  return `
    <h4>What stays as it is</h4>
    ${noteList(plan.notes)}
    <p>You can install now and leave it that way. This disc installs only once, so to get the new versions as well, cancel first and start this Mac. In the Finder, move a listed item to another place, or remove its label or lock. Put a missing folder back. Then shut this Mac down and open this installer again.</p>`;
}

export function renderUpgradeWizardStep(model: UpgradeWizardRenderModel): string {
  const { vm, status, step, selectedPackageIds, stageGuestTools, installError, installResult } = model;
  const plan = model.plan ?? { state: "checking" };
  const groups = upgradeWizardPackageGroups(status.packages);
  const discVersion = status.guestToolsDiscVersion ?? 17;
  const shaSnippet = status.catalogSha256 ? status.catalogSha256.slice(0, 16) : null;
  const release = status.targetOsVersion ?? "";
  // The number alone: "9.3" for "9.3 Beta 1".
  const releaseNumber = escapeHtml(release.split(" ")[0]);
  const releaseHtml = escapeHtml(release);
  const currentOs = `${status.alreadyUpgraded ? "SheepStation" : "Mac"} OS ${status.currentOsVersion}`;
  const readMeFallback = [
    `SheepStation OS ${release} Upgrade Disc`,
    "",
    `Installs the SheepStation OS ${release} boot splash screen (StartupScreen),`,
    "seamless desktop wallpapers, Read Me,",
    "and optional native PowerPC applications.",
    "",
    "Existing Mac files, preferences, and Apple System/Finder files are preserved.",
  ].join("\n");
  const readMeContent = status.readMeText?.trim() ? status.readMeText : readMeFallback;

  let stepBody = "";
  let stepActions = "";

  switch (step) {
    case "welcome": {
      stepBody = `
        <div class="upgrade-wizard__stage" data-upgrade-step="welcome">
          <div class="upgrade-wizard__hero">
            <div class="upgrade-wizard__emblem" aria-hidden="true">${releaseNumber}</div>
            <div class="upgrade-wizard__hero-copy">
              <span class="upgrade-wizard__eyebrow">Classic Mac OS Upgrade Installer</span>
              <h3 tabindex="-1">SheepStation OS ${releaseHtml}</h3>
              <p>Target Mac: <strong>${escapeHtml(vm.name)}</strong> (${escapeHtml(currentOs)})</p>
            </div>
          </div>
          <div class="upgrade-wizard__card">
            <h4>Release-pinned SHA-256 verification</h4>
            <p>SheepStation verifies the bundled Upgrade Disc catalog and media against the release-pinned SHA-256 digest${shaSnippet ? ` (<code>${escapeHtml(shaSnippet)}…</code>)` : ""} before modifying this Mac's disk. No private signing keys or online downloads are used.</p>
          </div>
          <div class="upgrade-wizard__card">
            <h4>What stays intact</h4>
            <ul>
              <li>Existing applications, documents, preferences, custom desktop backgrounds, Apple <code>System</code>, and <code>Finder</code> files remain untouched.</li>
              <li>An existing custom <code>System Folder:StartupScreen</code> is never overwritten.</li>
              <li>OS upgrades are forward-only (${escapeHtml(status.currentOsVersion)} to ${releaseHtml}). To keep a copy of this Mac as it is now, use <strong>Duplicate</strong> first.</li>
            </ul>
          </div>
        </div>`;
      stepActions = `
        <div class="modal-panel__actions upgrade-wizard__actions">
          <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
          <button class="btn btn-primary" data-modal="upgrade-next">Continue</button>
        </div>`;
      break;
    }

    case "readme": {
      stepBody = `
        <div class="upgrade-wizard__stage" data-upgrade-step="readme">
          <h3 tabindex="-1">Read Me</h3>
          <p class="ss-text-muted">Review the release notes from the verified Upgrade Disc before choosing packages.</p>
          <pre class="upgrade-wizard__readme" tabindex="0" role="region" aria-label="SheepStation OS ${releaseHtml} Read Me">${escapeHtml(readMeContent)}</pre>
          <p class="ss-text-muted">Installing OS ${releaseNumber} records a forward-only OS receipt. Experimental host integrations (Hosted OpenGL Preview, SheepStation Agent, MCP automation, Hybrid, and WebView) remain off by default.</p>
        </div>`;
      stepActions = `
        <div class="modal-panel__actions upgrade-wizard__actions">
          <button class="btn btn-secondary" data-modal="upgrade-back">Back</button>
          <span class="upgrade-wizard__spacer"></span>
          <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
          <button class="btn btn-primary" data-modal="upgrade-next">Continue</button>
        </div>`;
      break;
    }

    case "select": {
      const osCoreHtml = groups.osCore
        ? `<div class="upgrade-wizard__group">
            <h4>OS ${releaseNumber} Core</h4>
            ${renderPackageCheckbox(groups.osCore, true, {
              required: true,
              note: "Includes the C2 StartupScreen boot splash, seamless desktop wallpapers (preserving any custom background), and Read Me.",
            })}
          </div>`
        : "";
      const nativeRustHtml = groups.nativeRustApps.length > 0
        ? `<div class="upgrade-wizard__group">
            <h4>Native Rust Apps</h4>
            ${groups.nativeRustApps
              .map((pkg) =>
                renderPackageCheckbox(pkg, selectedPackageIds.has(pkg.packageId), {
                  note: `Removed optional apps cannot be re-installed from this forward-only Upgrade Disc once OS ${release} is installed.`,
                }))
              .join("")}
          </div>`
        : "";
      const classicAppsList = [...groups.classicSheepApps, ...groups.otherPackages];
      const classicAppsHtml = classicAppsList.length > 0
        ? `<div class="upgrade-wizard__group">
            <h4>Classic Sheep Apps</h4>
            ${classicAppsList
              .map((pkg) => renderPackageCheckbox(pkg, selectedPackageIds.has(pkg.packageId)))
              .join("")}
          </div>`
        : "";
      const guestToolsLabel = `Stage Guest Tools ${discVersion} Disc on Next Boot`;
      const guestToolsHtml = `
        <div class="upgrade-wizard__group">
          <h4>Guest Tools</h4>
          <label class="upgrade-wizard__pkg${status.guestToolsAvailable ? "" : " upgrade-wizard__pkg--disabled"}" for="upgrade-stage-guest-tools">
            <input type="checkbox"
                   id="upgrade-stage-guest-tools"
                   ${stageGuestTools && status.guestToolsAvailable ? "checked" : ""}
                   ${status.guestToolsAvailable ? "" : "disabled"} />
            <span class="upgrade-wizard__pkg-body">
              <span class="upgrade-wizard__pkg-title">
                <strong>${escapeHtml(guestToolsLabel)}</strong>
              </span>
              <span class="upgrade-wizard__pkg-desc">${
                status.guestToolsAvailable
                  ? "Optional: inserts the Guest Tools disc once the Mac finishes starting up to Finder."
                  : "Guest Tools disc is unavailable in this SheepStation build."
              }</span>
            </span>
          </label>
        </div>`;

      stepBody = `
        <div class="upgrade-wizard__stage" data-upgrade-step="select">
          <h3 tabindex="-1">Custom Select Packages</h3>
          <p class="ss-text-muted">Choose which verified components to install on <strong>${escapeHtml(vm.name)}</strong>.</p>
          <div class="upgrade-wizard__card" data-upgrade-plan aria-live="polite">${renderUpgradePlan(plan, vm.name)}</div>
          <div class="upgrade-wizard__packages" role="group" aria-label="Custom select packages">
            ${osCoreHtml}
            ${nativeRustHtml}
            ${classicAppsHtml}
            ${guestToolsHtml}
          </div>
          <p class="upgrade-wizard__safety-note">Hosted OpenGL Preview, SheepStation Agent, MCP automation, Hybrid, and WebView remain off by default.</p>
        </div>`;
      stepActions = `
        <div class="modal-panel__actions upgrade-wizard__actions">
          <button class="btn btn-secondary" data-modal="upgrade-back">Back</button>
          <span class="upgrade-wizard__spacer"></span>
          <button class="btn btn-secondary" data-modal="cancel">Cancel</button>
          <button class="btn btn-primary" data-modal="upgrade-install" ${plan.state === "ready" ? "" : "disabled"}>Install</button>
        </div>`;
      break;
    }

    case "progress": {
      if (installError) {
        stepBody = `
          <div class="upgrade-wizard__stage" data-upgrade-step="progress">
            <h3 tabindex="-1">Installation Could Not Finish</h3>
            <p class="modal-panel__error" role="alert">${escapeHtml(installError)}</p>
            <p class="ss-text-muted">The disk is not left half upgraded, but the installation may still complete: SheepStation finishes or undoes it the next time you start this Mac or open this installer.</p>
          </div>`;
        stepActions = `
          <div class="modal-panel__actions upgrade-wizard__actions">
            <button class="btn btn-secondary" data-modal="upgrade-back">Back</button>
            <button class="btn btn-secondary" data-modal="cancel">Close</button>
          </div>`;
      } else {
        stepBody = `
          <div class="upgrade-wizard__stage upgrade-wizard__stage--progress" data-upgrade-step="progress">
            <h3 tabindex="-1">Installing SheepStation OS ${releaseHtml}…</h3>
            <p class="upgrade-wizard__status" aria-live="polite">Verifying release-pinned SHA-256 catalog and writing selected packages to ${escapeHtml(vm.name)}…</p>
            <progress class="upgrade-wizard__progress" aria-label="Installing SheepStation OS ${releaseHtml}"></progress>
            <p class="ss-text-muted">Keep this window open until installation finishes.</p>
          </div>`;
        stepActions = `
          <div class="modal-panel__actions upgrade-wizard__actions">
            <button class="btn btn-secondary" data-modal="cancel" disabled>Cancel</button>
          </div>`;
      }
      break;
    }

    case "done": {
      const installedIds = new Set(installResult?.installedPackages ?? [...selectedPackageIds]);
      const installedNames = status.packages
        .filter((pkg) => installedIds.has(pkg.packageId))
        .map((pkg) => pkg.title);
      if (installedNames.length === 0) installedNames.push(`OS ${releaseNumber} Core`);
      const stagedTools = installResult?.guestToolsStaged ?? stageGuestTools;
      const notes = installResult?.notes ?? [];
      const notesHtml = notes.length > 0
        ? `<div class="upgrade-wizard__card" data-upgrade-notes>
            <h4>What stayed as it was</h4>
            ${noteList(notes)}
            <p>You can keep using this. The next SheepStation OS upgrade tries again.</p>
          </div>`
        : "";
      stepBody = `
        <div class="upgrade-wizard__stage" data-upgrade-step="done">
          <div class="upgrade-wizard__hero upgrade-wizard__hero--done">
            <div class="upgrade-wizard__emblem" aria-hidden="true">✓</div>
            <div class="upgrade-wizard__hero-copy">
              <span class="upgrade-wizard__eyebrow">Installation Complete</span>
              <h3 tabindex="-1">${escapeHtml(vm.name)} is ready for OS ${releaseHtml}</h3>
              <p>${installResult?.startupPictureInstalled
                ? `Start this Mac to see the SheepStation OS ${releaseHtml} boot splash screen.`
                : "Start this Mac to use it. It keeps the startup picture it had."}</p>
            </div>
          </div>
          <div class="upgrade-wizard__card">
            <h4>Installed components</h4>
            <ul>
              ${installedNames.map((name) => `<li><strong>${escapeHtml(name)}</strong></li>`).join("")}
              ${stagedTools
                ? `<li><strong>Guest Tools ${discVersion}</strong>: staged to insert after startup reaches Finder.</li>`
                : `<li>Guest Tools staging was left unchecked (not queued).</li>`}
            </ul>
          </div>
          ${notesHtml}
        </div>`;
      stepActions = `
        <div class="modal-panel__actions upgrade-wizard__actions">
          <button class="btn btn-secondary" data-modal="upgrade-done">Done</button>
          <button class="btn btn-primary" data-modal="upgrade-start">Done &amp; Start Mac</button>
        </div>`;
      break;
    }
  }

  return `${renderStepBar(step)}${stepBody}${stepActions}`;
}

export async function showUpgradeWizardModal(
  vm: VmProfile,
  status: UpgradeDiscStatus,
  opener?: HTMLElement | null,
): Promise<UpgradeWizardOutcome> {
  let step: UpgradeWizardStep = "welcome";
  const selectedPackageIds = new Set<string>(defaultSelectedPackageIds(status));
  if (status.packages.some((pkg) => pkg.packageId === OS_CORE_PACKAGE_ID)) {
    selectedPackageIds.add(OS_CORE_PACKAGE_ID);
  }
  let stageGuestTools = false;
  let plan: UpgradePlan = { state: "checking" };
  let planRunning = false;
  let planOutdated = false;
  let installError: string | null = null;
  let installResult: UpgradeInstallResult | null = null;

  return openModal<UpgradeWizardOutcome>({
    id: "install-os93-upgrade-modal",
    title: `SheepStation OS ${status.targetOsVersion ?? ""} Installer`,
    panelClass: "modal-panel--wide upgrade-wizard-panel",
    cancelValue: "cancelled",
    opener,
    busy: () => store.storageBusy,
    body: `<div class="upgrade-wizard" data-upgrade-wizard></div>`,
    wire(shell) {
      const root = shell.query<HTMLElement>("[data-upgrade-wizard]");
      if (!root) return null;

      const restoreStorageBusy = (
        prevBusy: typeof store.storageBusy,
      ) => {
        store.storageBusy = store.storageBusySuspendedCount > 0
          ? null
          : (store.storageBusyStack[store.storageBusyStack.length - 1] ?? prevBusy ?? null);
      };

      const orderedSelection = () => {
        const ids = status.packages
          .map((pkg) => pkg.packageId)
          .filter((id) => id === OS_CORE_PACKAGE_ID || selectedPackageIds.has(id));
        return ids.includes(OS_CORE_PACKAGE_ID) ? ids : [OS_CORE_PACKAGE_ID, ...ids];
      };

      // Only this part of the step changes, so the focus stays where the user put it.
      const showPlan = (next: UpgradePlan) => {
        plan = next;
        if (step !== "select") return;
        const box = root.querySelector<HTMLElement>("[data-upgrade-plan]");
        if (box) box.innerHTML = renderUpgradePlan(plan, vm.name);
        const install = root.querySelector<HTMLButtonElement>('[data-modal="upgrade-install"]');
        if (install) install.disabled = plan.state !== "ready";
      };

      // One check at a time: each holds the Mac's storage. A change made meanwhile checks again.
      const checkPlan = async () => {
        showPlan({ state: "checking" });
        planOutdated = true;
        if (planRunning) return;
        planRunning = true;
        let next: UpgradePlan = plan;
        while (planOutdated) {
          planOutdated = false;
          try {
            const notes = await invokeIpc("preview_bundled_os93_upgrade", {
              id: vm.id,
              selectedPackageIds: orderedSelection(),
            });
            next = { state: "ready", notes };
          } catch (err) {
            next = { state: "refused", reason: errorMessage(err) };
          }
        }
        planRunning = false;
        showPlan(next);
      };

      const runInstall = async () => {
        step = "progress";
        installError = null;
        renderStep();

        const prevBusy = store.storageBusy;
        store.storageBusy = {
          vmId: vm.id,
          label: `Installing OS ${status.targetOsVersion ?? ""} on ${vm.name}`,
          detail: "Verifying release-pinned SHA-256 catalog and installing selected packages.",
        };
        try {
          installResult = await invokeIpc("install_bundled_os93_upgrade", {
            id: vm.id,
            selectedPackageIds: orderedSelection(),
            stageGuestTools: Boolean(stageGuestTools && status.guestToolsAvailable),
          });
          const refreshedVms = await store.hooks.loadVms();
          if (Array.isArray(refreshedVms) && refreshedVms.length > 0) {
            store.vms = refreshedVms;
          }
          await refreshUpgradeDiscStatus(vm.id, false);
          await emit("vm-updated", { id: vm.id });
          store.requestRender();
          restoreStorageBusy(prevBusy);
          step = "done";
          const nextFocus = renderStep();
          shell.focus(nextFocus);
        } catch (err) {
          restoreStorageBusy(prevBusy);
          installError = errorMessage(err);
          const nextFocus = renderStep();
          shell.focus(nextFocus);
        }
      };

      const renderStep = (): HTMLElement | null => {
        root.innerHTML = renderUpgradeWizardStep({
          vm,
          status,
          step,
          selectedPackageIds,
          stageGuestTools,
          plan,
          installError,
          installResult,
        });

        for (const cancelBtn of root.querySelectorAll<HTMLElement>('[data-modal="cancel"]')) {
          cancelBtn.addEventListener("click", () => shell.cancel());
        }

        const nextBtn = root.querySelector<HTMLButtonElement>('[data-modal="upgrade-next"]');
        nextBtn?.addEventListener("click", () => {
          if (shell.isBlocked()) return;
          if (step === "welcome") step = "readme";
          else if (step === "readme") step = "select";
          shell.focus(renderStep());
          if (step === "select") void checkPlan();
        });

        const backBtn = root.querySelector<HTMLButtonElement>('[data-modal="upgrade-back"]');
        backBtn?.addEventListener("click", () => {
          if (shell.isBlocked()) return;
          installError = null;
          if (step === "readme") step = "welcome";
          else if (step === "select") step = "readme";
          else if (step === "progress") step = "select";
          shell.focus(renderStep());
          if (step === "select") void checkPlan();
        });

        for (const checkbox of root.querySelectorAll<HTMLInputElement>("input[data-upgrade-package]")) {
          checkbox.addEventListener("change", () => {
            const pkgId = checkbox.dataset.upgradePackage;
            if (!pkgId || pkgId === OS_CORE_PACKAGE_ID) return;
            if (checkbox.checked) selectedPackageIds.add(pkgId);
            else selectedPackageIds.delete(pkgId);
            void checkPlan();
          });
        }

        const guestToolsCheck = root.querySelector<HTMLInputElement>("#upgrade-stage-guest-tools");
        guestToolsCheck?.addEventListener("change", () => {
          stageGuestTools = guestToolsCheck.checked;
        });

        const installBtn = root.querySelector<HTMLButtonElement>('[data-modal="upgrade-install"]');
        installBtn?.addEventListener("click", () => {
          if (shell.isBlocked() || plan.state !== "ready") return;
          void runInstall();
        });

        const doneBtn = root.querySelector<HTMLButtonElement>('[data-modal="upgrade-done"]');
        doneBtn?.addEventListener("click", () => {
          if (shell.isBlocked()) return;
          shell.resolveWith("done");
        });

        const startBtn = root.querySelector<HTMLButtonElement>('[data-modal="upgrade-start"]');
        startBtn?.addEventListener("click", () => {
          if (shell.isBlocked()) return;
          shell.resolveWith("start");
        });

        const stepHeading = root.querySelector<HTMLElement>(".upgrade-wizard__stage h3");
        if (step === "readme") {
          return root.querySelector<HTMLElement>(".upgrade-wizard__readme") ?? stepHeading ?? nextBtn;
        }
        if (step === "select") {
          return stepHeading ?? installBtn;
        }
        if (step === "progress") {
          return stepHeading ?? backBtn ?? root.querySelector<HTMLElement>('[data-modal="cancel"]');
        }
        if (step === "done") {
          return stepHeading ?? startBtn ?? doneBtn;
        }
        return stepHeading ?? nextBtn;
      };

      return renderStep();
    },
  });
}
