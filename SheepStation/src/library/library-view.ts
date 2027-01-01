import { OS93_EJECT_FALLBACK, os93SnapshotRestriction, usesOs93SetupCd, needsOs93RetryCd, canBeginOs93, OS93_STEPS, installedOsLabel } from "../shared/os93-setup.ts";
import { renderDisclosure } from "../shared/disclosure.ts";
import { invoke } from "@tauri-apps/api/core";
import { getPref, prefsLoadedFor } from "../settings/prefs-cache.ts";
import { ensurePrefsLoaded, vdeLaunchNoticeFor } from "../settings-window/mac-settings.ts";
import { renderConsoleDeviceStatuses } from "../sdl3-console/console-controller.ts";
import { lockButtonTitle } from "../shared/console-pointer-lock.ts";
import { transportStatusView } from "../shared/console-status.ts";
import { renderEngineWarningBanner, renderQuarantineBanner } from "../shared/engine-warning.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { formatElapsed } from "../shared/format.ts";
import { formatFrontAppDisplay } from "../shared/front-app.ts";
import { renderHangWatchNotice } from "../shared/hang-watch.ts";
import { installJustFinished, renderInstallCallout } from "../shared/install-callouts.ts";
import type { MediaHealthSummary, SnapshotSummary, VmProfile } from "../shared/ipc-types.ts";
import {
  mergeProfileMediaHealth,
  renderLaunchRecoveryBanner,
  renderMediaHealthBadge,
  type LibrarySortOrder,
  type LibraryTargetFilter,
} from "../shared/library-ux.ts";
import { INSTALLER_MEDIA_GUIDE_URL } from "../shared/media-refusal.ts";
import { canRestartMac } from "../shared/power-actions.ts";
import { projectFileUrl } from "../shared/project-links.ts";
import { renderMcpControlBanner } from "../shared/mcp-consent.ts";
import { renderCpuUsage } from "./cpu-usage.ts";
import { renderShutdownStallNotice, type ShutdownWatchView } from "../shared/shutdown-stall.ts";
import {
  findActiveSuspendedSnapshot,
  primaryLaunchButtonLabel,
  renderSnapshotsSection,
  runningSnapshotActions,
} from "../shared/snapshots.ts";
import { startBlockedAttributes } from "../shared/start-blocked.ts";
import { machineTargetSummary, newWorldInstallPhase, opticalDeviceReadiness } from "../shared/vm-state.ts";
import { osIconFamilyForVm, renderOsIcon } from "../shared/os-icons.ts";
import { store } from "../state/app-store.ts";
import { workDiskVolume, writableVolumesFor } from "./media-modals.ts";
import { refreshUpgradeDiscStatus } from "./upgrade-wizard.ts";

export const EMULATOR_BUILD_GUIDE_URL = projectFileUrl(
  "SheepStation/DEVELOPMENT.md#build-the-engine-and-development-app",
);

export function shutdownStallNoticeFor(
  vmId: string,
  name: string,
  placement: "console" | "library",
): string {
  if (!store.runningVmIds.has(vmId)) return "";
  return renderShutdownStallNotice(vmId, store.shutdownStalls.view(vmId, name, Date.now()), placement);
}

export async function refreshShutdownWatch(vmId: string): Promise<boolean> {
  const watch = await invoke<ShutdownWatchView | null>("get_shutdown_watch", { id: vmId }).catch(() => undefined);
  if (watch === undefined) return false;
  const name = store.vms.find((vm) => vm.id === vmId)?.name ?? "This Mac";
  return store.shutdownStalls.update(vmId, name, watch, Date.now());
}

export function hangWatchNoticeFor(vm: VmProfile, placement: "console" | "library"): string {
  if (!store.runningVmIds.has(vm.id) || store.sleepingVmIds.has(vm.id)) return "";
  return renderHangWatchNotice(vm.id, store.hangWatches.view(vm.id, canRestartMac(vm)), placement);
}

export function renderVmRow(vm: VmProfile): string {
  const isRunning = store.runningVmIds.has(vm.id);
  const isSleeping = isRunning && store.sleepingVmIds.has(vm.id);
  const hasSuspended = !isRunning && hasSuspendedSession(store.snapshotsByVm.get(vm.id));
  const isSelected = vm.id === store.selectedVmId;
  const screenshotSrc = store.vmScreenshots.get(vm.id);
  const detected = escapeHtml(installedOsLabel(vm, store.upgradeDiscStatusByVm.get(vm.id)));
  const targetLabel = detected || machineTargetSummary(vm);
  const upgradeStatus = store.upgradeDiscStatusByVm.get(vm.id);
  const badges = [
    upgradeStatus?.alreadyUpgraded
      ? `<span class="vm-row__badge vm-row__badge--os93">OS ${escapeHtml(upgradeStatus.currentOsVersion)}</span>`
      : "",
    vm.disposable ? '<span class="vm-row__badge">Spare</span>' : "",
  ].filter(Boolean).join(" ");
  const launchTs = store.vmLaunchTimestamps.get(vm.id);
  const elapsed = isRunning && launchTs ? formatElapsed(launchTs) : "";
  const stateLabel = !isRunning
    ? (hasSuspended ? "Suspended" : "Stopped")
    : isSleeping
      ? `Sleeping${elapsed ? " · " + elapsed : ""}`
      : `Running${elapsed ? " · " + elapsed : ""}`;
  return `
    <div class="vm-row ${isRunning ? "vm-row--running" : ""} ${isSelected ? "vm-row--selected" : ""}"
         data-id="${escapeAttr(vm.id)}"
         data-name="${escapeAttr(vm.name)}"
         data-action="select-vm"
         role="option"
         aria-selected="${isSelected}"
         tabindex="0">
      <div class="vm-row__thumb">
        ${screenshotSrc
          ? `<img src="${screenshotSrc}" alt="" class="vm-row__thumb-img" />`
          : renderOsIcon(osIconFamilyForVm(vm, upgradeStatus), { className: "vm-row__os-icon", size: 36 })
        }
        ${isRunning ? '<span class="vm-row__live-dot"></span>' : ""}
      </div>
      <div class="vm-row__info">
        <span class="vm-row__name" title="${escapeAttr(vm.name)}">${escapeHtml(vm.name)}${badges ? ` ${badges}` : ""}</span>
        <span class="vm-row__meta">${targetLabel}${vm.disposable ? " · Disposable copy" : ""}</span>
        <span class="vm-row__state">${stateLabel}</span>
      </div>
    </div>
  `;
}

export function renderLibraryLoadError(detail: string): string {
  return `
    <div class="empty-state" role="alert">
      <div class="empty-icon" aria-hidden="true">⚠</div>
      <span class="empty-state__eyebrow">Library</span>
      <h2>Your Macs could not be loaded</h2>
      <p>Your Macs are still on disk. SheepStation will not change the library until it can read
         the existing one, so nothing has been lost by this error.</p>
      <pre class="empty-state__detail">${escapeHtml(detail)}</pre>
      <div class="empty-state__actions">
        <button class="btn btn-primary" data-action="reload-library">Try Again</button>
        <button class="btn btn-secondary" data-action="reveal-library">Show Library in Finder</button>
        <button class="btn btn-secondary" data-action="show-help">Help</button>
      </div>
    </div>
  `;
}

export function renderFirstRunSetup(): string {
  return `<div class="empty-state" role="region" aria-labelledby="first-run-heading">
    <h2 id="first-run-heading">Choose the emulator</h2>
    <p>Locate a SheepStation build of SheepShaver before creating a Mac.</p>
    <button class="btn btn-secondary" data-action="choose-emulator">Choose SheepShaver…</button>
    <a href="${EMULATOR_BUILD_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Build guide</a>
  </div>`;
}

export function renderEmptyState(): string {
  return `<div class="empty-state"><h2>No Macs yet</h2>
    <p>Click New Mac… to set up Mac OS 9.2.2.</p>
    <p class="ss-text-muted" data-first-run-needs>You supply a universal Mac OS 9.2.2 installer image or an installed system disk.</p>
    <a href="${INSTALLER_MEDIA_GUIDE_URL}" target="_blank" rel="noopener noreferrer">Installer guide</a>
  </div>`;
}

export function macStartBlockedReason(): string | null {
  return store.emulatorUnavailable
    ? "SheepStation cannot find the SheepShaver emulator engine, so it cannot start a Mac yet."
    : null;
}

export function blockedWhenNoEngine(): string {
  return startBlockedAttributes(
    macStartBlockedReason(),
    launchRecoveryRendered() ? "launch-recovery" : null,
  );
}

export function launchRecoveryRendered(): boolean {
  if (store.currentView !== "library" || !store.errorBanner) return false;
  return !(store.vms.length === 0 && !store.libraryLoadError && store.emulatorUnavailable);
}

export function refreshMediaHealthForVm(macId: string, force = false): void {
  if (store.runningVmIds.has(macId)) return;
  if (!force && store.vmMediaHealth.has(macId)) return;
  if (store.vmMediaHealthInFlight.has(macId)) return;
  store.vmMediaHealthInFlight.add(macId);
  void invoke<MediaHealthSummary>("get_vm_media_health", { id: macId })
    .then((summary) => {
      const prev = store.vmMediaHealth.get(macId);
      store.vmMediaHealth.set(macId, summary);
      if (
        store.currentView === "library"
        && store.selectedVmId === macId
        && JSON.stringify(prev) !== JSON.stringify(summary)
      ) {
        store.requestRender();
      }
    })
    .catch(() => {
      // Transient metadata check failure.
    })
    .finally(() => {
      store.vmMediaHealthInFlight.delete(macId);
    });
}

export function renderErrorBanner(): string {
  let html = renderLaunchRecoveryBanner({
    errorBanner: store.errorBanner,
    errorBannerVmId: store.errorBannerVmId,
    errorMacName: store.errorBannerVmId
      ? store.vms.find((vm) => vm.id === store.errorBannerVmId)?.name
      : undefined,
    selectedVmId: store.selectedVmId,
    emulatorUnavailable: store.emulatorUnavailable,
    buildGuideUrl: EMULATOR_BUILD_GUIDE_URL,
  });
  html += renderEngineWarningBanner(store.engineStatus);
  if (store.quarantineDetected) {
    html += renderQuarantineBanner();
  }
  return html;
}

function hasSuspendedSession(snapshots: SnapshotSummary[] | undefined): boolean {
  return Boolean(findActiveSuspendedSnapshot(snapshots ?? []));
}

/** Macs whose snapshot list readMissingSnapshotLists() is reading right now. */
const snapshotListsInFlight = new Set<string>();

/**
 * Read the snapshot list of every Mac that has none yet, so the Mac list can say "Suspended"
 * before anyone selects that Mac. Without this a suspended Mac read "Stopped" after each launch.
 * Call it from the Library window only, after its first draw: it may redraw the Library.
 *
 * A list that cannot be read stays unread, so selecting or starting that Mac reads it again.
 */
export async function readMissingSnapshotLists(profiles: readonly Pick<VmProfile, "id">[]): Promise<void> {
  const unread = profiles
    .map((profile) => profile.id)
    .filter((id) => !store.snapshotsLoadedForVm.has(id) && !snapshotListsInFlight.has(id));
  const foundSuspended = await Promise.all(unread.map(async (id) => {
    snapshotListsInFlight.add(id);
    try {
      const list = await invoke<SnapshotSummary[]>("list_vm_snapshots", { id });
      // refreshSnapshotsForVm() may have stored a newer list while this one was waiting.
      if (store.snapshotsLoadedForVm.has(id)) return false;
      store.snapshotsByVm.set(id, list);
      store.snapshotsLoadedForVm.add(id);
      return hasSuspendedSession(list);
    } catch {
      return false;
    } finally {
      snapshotListsInFlight.delete(id);
    }
  }));
  if (foundSuspended.includes(true) && store.currentView === "library") store.requestRender();
}

export async function refreshSnapshotsForVm(macId: string, shouldRender = true): Promise<void> {
  try {
    const list = await invoke<SnapshotSummary[]>("list_vm_snapshots", { id: macId });
    const prev = store.snapshotsByVm.get(macId);
    const wasLoaded = store.snapshotsLoadedForVm.has(macId);
    store.snapshotsByVm.set(macId, list);
    store.snapshotsLoadedForVm.add(macId);
    // The selected Mac shows its whole list; any other Mac shows only whether it is suspended.
    const visibleChange = store.selectedVmId === macId
      ? !wasLoaded || JSON.stringify(prev) !== JSON.stringify(list)
      : hasSuspendedSession(prev) !== hasSuspendedSession(list);
    if (shouldRender && store.currentView === "library" && visibleChange) {
      store.requestRender();
    }
  } catch {
    store.snapshotsLoadedForVm.add(macId);
  }
}

export function renderDetailPane(): string {
  const vm = store.vms.find((candidate) => candidate.id === store.selectedVmId);
  if (!vm) {
    return `<div class="detail-header"><div class="detail-header__actions"><button class="btn btn-secondary" disabled>Mac Settings…</button><button class="btn btn-primary" disabled>Start Up</button></div></div>`;
  }
  const id = escapeAttr(vm.id);
  const running = store.runningVmIds.has(vm.id);
  if (!store.snapshotsLoadedForVm.has(vm.id)) {
    void refreshSnapshotsForVm(vm.id);
  }
  const snapshotBusyLabel = store.snapshotBusyByVm.get(vm.id) ?? null;
  const snapshotBusy = Boolean(snapshotBusyLabel);
  const transientDiscAttached = running && store.transientDiscAttachedVmIds.has(vm.id);
  const snapshotRestriction = os93SnapshotRestriction(vm)
    ?? (transientDiscAttached ? "Detach SheepStation Disc before saving a snapshot or suspending this Mac." : null);
  const snapshotsHtml = renderSnapshotsSection({
    saveRestriction: snapshotRestriction,
    restoreRestriction: vm.os93_setup ? snapshotRestriction : null,
    macId: vm.id,
    isRunning: running,
    isBusy: snapshotBusy,
    busyLabel: snapshotBusyLabel,
    snapshots: store.snapshotsByVm.get(vm.id) ?? [],
    resyncRtc: store.snapshotResyncRtcByVm.get(vm.id) ?? false,
    loaded: store.snapshotsLoadedForVm.has(vm.id),
  });
  const upgradeStatus = store.upgradeDiscStatusByVm.get(vm.id);
  if (!upgradeStatus) {
    void refreshUpgradeDiscStatus(vm.id);
  }
  if (!running) {
    refreshMediaHealthForVm(vm.id);
    const mediaHealthHtml = renderMediaHealthBadge(
      mergeProfileMediaHealth(vm, store.vmMediaHealth.get(vm.id) ?? null),
      vm.id,
    );
    const hasSuspended = hasSuspendedSession(store.snapshotsByVm.get(vm.id));
    const setup = canBeginOs93(vm, upgradeStatus);
    const canContinue = setup && usesOs93SetupCd(vm) && vm.os93_setup !== "checking";
    const launchLabel = canContinue && !hasSuspended ? "Continue Setup" : escapeHtml(primaryLaunchButtonLabel(hasSuspended));
    const launchDisabled = snapshotBusy ? " disabled" : blockedWhenNoEngine();
    const spareBanner = vm.disposable
      ? `<div class="setup-callout" role="note" data-spare-mac-notice>
          <strong>Disposable Spare Mac</strong>
          <p>This is a disposable copy with camera, microphone, networking, redirects, automation, clipboard, and host shares turned off. Changes stay on this copy only; it is not a security sandbox.</p>
          <button class="btn btn-secondary btn-sm" data-action="discard-spare" data-id="${id}">Discard Spare Mac…</button>
        </div>`
      : "";
    let upgradeCallout = "";
    if (upgradeStatus?.alreadyUpgraded) {
      const removableApps = upgradeStatus.packages.filter((pkg) => pkg.installed && pkg.kind === "app");
      const removeButtons = removableApps
        .map((pkg) => `<button class="btn btn-secondary btn-sm" data-action="remove-upgrade-package" data-id="${id}" data-package-id="${escapeAttr(pkg.packageId)}">Remove ${escapeHtml(pkg.title)}…</button>`)
        .join("");
      const stagedNote = upgradeStatus.guestToolsStagedOnNextBoot
        ? `<p class="ss-text-muted" data-guest-tools-staged-note>Guest Tools ${escapeHtml(String(upgradeStatus.guestToolsDiscVersion ?? 17))} will insert on next boot once Finder finishes starting up.</p>`
        : "";
      upgradeCallout = `<div class="setup-callout upgrade-status-callout" role="note" data-os93-upgraded-notice>
        <strong>OS ${escapeHtml(upgradeStatus.currentOsVersion)}</strong>
        <p>SheepStation OS ${escapeHtml(upgradeStatus.currentOsVersion)} is installed on this Mac.</p>
        ${stagedNote}
        ${removeButtons ? `<div class="upgrade-status-callout__actions">${removeButtons}</div>` : ""}
        <p class="ss-text-muted" data-os93-downgrade-note>To go back to an earlier version, restore a disk backup made before the upgrade.</p>
      </div>`;
    } else if (upgradeStatus?.currentOsVersion === "unknown" && upgradeStatus.ineligibleReason) {
      upgradeCallout = `<div class="setup-callout upgrade-status-callout" role="note" data-os-version-unknown>
        <strong>OS Version Unknown</strong>
        <p>${escapeHtml(upgradeStatus.ineligibleReason)}</p>
      </div>`;
    }
    if (setup) {
      const retry = vm.os93_setup === "incomplete";
      const checking = vm.os93_setup === "checking";
      const chooseCdLabel = !vm.os93_setup ? "Choose CD & Set Up…" : needsOs93RetryCd(vm) ? "Retry with CD…" : "Change CD…";
      const disabled = hasSuspended || snapshotBusy ? "disabled" : "";
      upgradeCallout += `<div class="setup-callout upgrade-status-callout" role="status" data-os93-setup>
        <div class="upgrade-status-callout__actions">
          <button class="btn btn-secondary btn-sm" data-action="begin-os93-setup" data-id="${id}" ${disabled}>${chooseCdLabel}</button>
        </div>
        <strong>${retry ? "OS 9.3 setup needs attention" : checking ? "Checking OS 9.3 installation" : "Set up OS 9.3"}</strong>
        <p>${escapeHtml(vm.name)}. ${retry ? "The installation is incomplete. Keep your backup and use the same universal 9.2.2 CD to retry. Resolve any file conflicts first." : checking ? "Shut down normally to verify the installation. Start this Mac to continue if needed." : canContinue ? "When you continue, both discs are reattached automatically." : "Use the universal Mac OS 9.2.2 CD with 256 MB, the automatic ROM and Remember PRAM settings on."}</p>
        ${checking ? "" : renderDisclosure({ summary: "Setup steps", body: OS93_STEPS })}
        ${hasSuspended ? "<p>Resume and shut down this Mac before setting up OS 9.3.</p>" : ""}
      </div>`;
    }
    return `<div class="detail-header"><div class="detail-header__actions">
      <button class="btn btn-secondary detail-header__configure" data-action="settings" data-id="${id}">Mac Settings…</button>
      <button class="btn btn-primary" data-action="launch" data-id="${id}"${launchDisabled}>${launchLabel}</button>
    </div></div>${spareBanner}${upgradeCallout}${mediaHealthHtml}${snapshotsHtml}`;
  }
  const frontApp = formatFrontAppDisplay(store.consoleFrontAppByVm.get(vm.id));
  const quiet = store.sdl3HostAudioQuietByVm.get(vm.id) ?? false;
  const fullscreen = store.sdl3FullscreenByVm.get(vm.id) ?? false;
  const seamless = store.sdl3SeamlessByVm.get(vm.id) ?? false;
  const mediaCapture = store.mediaCaptureByVm.get(vm.id);
  const micLive = Boolean(mediaCapture?.mic_enabled || mediaCapture?.mic_active);
  const micBadgeLabel = mediaCapture?.mic_active
    ? `Microphone live${mediaCapture.mic_device ? `: ${mediaCapture.mic_device}` : ""}`
    : `Microphone ready${mediaCapture?.mic_device ? `: ${mediaCapture.mic_device}` : ""}`;
  const camLive = Boolean(mediaCapture?.camera_enabled || mediaCapture?.camera_active);
  const camDeviceLabel = mediaCapture?.camera_device === "__test_pattern__"
    ? "Test Pattern"
    : (mediaCapture?.camera_device || "");
  const camBadgeLabel = mediaCapture?.camera_active
    ? `Camera live${camDeviceLabel ? `: ${camDeviceLabel}` : ""}`
    : `Camera ready${camDeviceLabel ? `: ${camDeviceLabel}` : ""}`;
  const resLocked = store.sdl3ResolutionLocked.has(vm.id);
  let runningUpgradeCallout = "";
  if (vm.os93_setup && !upgradeStatus?.alreadyUpgraded) {
    const checking = vm.os93_setup === "checking";
    const retryFromDisk = needsOs93RetryCd(vm);
    const title = checking ? "Verify OS 9.3 installation" : retryFromDisk ? "OS 9.3 setup needs attention" : "OS 9.3 setup in progress";
    const instructions = checking
      ? `<p>Shut down normally to verify the installed files. ${OS93_EJECT_FALLBACK}</p>`
      : retryFromDisk
        ? "<p>This Mac started from the hard disk. To finish setup, shut down this Mac and choose Retry with CD in the Library. Use your universal Mac OS 9.2.2 CD.</p>"
        : OS93_STEPS + "<p>If setup was interrupted, shut down this Mac and choose Change CD in the Library to resume from your universal 9.2.2 CD. Guest Tools are separate.</p>";
    runningUpgradeCallout = `<div class="setup-callout" role="status" data-os93-setup><strong>${title}</strong>${instructions}</div>`;
  }
  const hotkeyPref = prefsLoadedFor() === vm.id ? getPref("hotkey") : "";
  const unclassicDiskAttached = store.unclassicDiskAttachedVmIds.has(vm.id);
  const opticalReady = opticalDeviceReadiness(vm).ready && !vm.exchange_disk && !unclassicDiskAttached;
  const hasDisc = !usesOs93SetupCd(vm) && Boolean(vm.runtime_optical_media);
  // Once a Work Disk exists the button opens its page (Add Files…, Attach): attaching again only
  // answered with a message and left no visible way to put files on the disk.
  const canWorkDisk = !vm.os93_setup && Boolean(writableVolumesFor(vm.id)?.supported ?? false);
  const vdeNotice = vdeLaunchNoticeFor(vm.id).visible;
  const queue = store.launchQueueByVm.get(vm.id);
  const queueView = queue?.waiting ? transportStatusView("connecting", queue) : null;
  const snapshotButtons = runningSnapshotActions(snapshotBusy, snapshotRestriction)
    .map((item) => `<button class="btn btn-secondary" data-action="${item.action}" data-id="${id}" title="${escapeAttr(item.title)}"${item.disabled ? " disabled" : ""}>${escapeHtml(item.label)}</button>`)
    .join("");
  return `
    <div class="detail-header"><div class="detail-header__actions">
      <button class="btn btn-secondary detail-header__configure" data-action="settings" data-id="${id}">Mac Settings…</button>
      <button class="btn btn-secondary" data-action="console-power" data-id="${id}">Power…</button>
      <button class="btn btn-primary" data-action="show-vm" data-id="${id}">Bring Display to Front</button>
    </div></div>
    <section class="sdl3-running-panel" aria-label="Running Mac controls">
      <div class="sdl3-running-panel__meta">
        <span>Active app: <strong data-sdl3-front-app>${escapeHtml(frontApp)}</strong></span>
        ${renderCpuUsage(store.sdl3CpuPctByVm.get(vm.id))}
        ${micLive ? `<span data-sdl3-mic-status><strong>${escapeHtml(micBadgeLabel)}</strong></span>` : ""}
        ${camLive ? `<span data-sdl3-camera-status><strong>${escapeHtml(camBadgeLabel)}</strong></span>` : ""}
        <span class="ss-text-muted">${escapeHtml(lockButtonTitle(false, hotkeyPref))}</span>
      </div>
      ${queueView ? `<div class="setup-callout" role="status" data-sdl3-admission-callout>
        <strong>${escapeHtml(queueView.heading)}</strong>
        <p>${escapeHtml(queueView.copy)}</p>
        ${queueView.cancel ? `<button class="btn btn-secondary" data-action="cancel-queued-start" data-id="${id}">Cancel Start</button>` : ""}
      </div>` : ""}
      ${vdeNotice?.detail ? `<div class="setup-callout error" role="status">
        <strong>Networking could not start</strong>
        <p>${escapeHtml(vdeNotice.detail)}</p>
        <button class="btn btn-secondary" data-action="dismiss-vde-launch-error" data-id="${id}" data-launch-id="${vdeNotice.launchId}">Dismiss</button>
      </div>` : ""}
      ${runningUpgradeCallout}
      ${renderConsoleDeviceStatuses(vm, true)}
      ${renderMcpControlBanner(store.mcpControlByVm.get(vm.id) ?? null, vm.id)}
      <div class="sdl3-running-panel__controls">
        ${snapshotButtons}
        <button class="btn btn-secondary" data-action="toggle-sdl3-resolution-lock" data-id="${id}" aria-pressed="${resLocked ? "true" : "false"}">${resLocked ? "Unlock Resolution" : "Lock Resolution"}</button>
        <button class="btn btn-secondary" data-action="toggle-sdl3-fullscreen" data-id="${id}">${fullscreen ? "Exit Full Screen" : "Full Screen"}</button>
        ${vm.disposable ? "" : `<button class="btn btn-secondary" data-action="toggle-sdl3-seamless" data-id="${id}" aria-pressed="${seamless ? "true" : "false"}">${seamless ? "Exit Seamless" : "Seamless Mode"}</button>`}
        <button class="btn btn-secondary" data-action="toggle-sdl3-audio" data-id="${id}">${quiet ? "Unmute Sound" : "Mute Sound"}</button>
        ${micLive ? `<button class="btn btn-secondary" data-action="disconnect-sdl3-mic" data-id="${id}">Disconnect Microphone</button>` : ""}
        ${camLive ? `<button class="btn btn-secondary" data-action="disconnect-sdl3-camera" data-id="${id}">Disconnect Camera</button>` : ""}
        <button class="btn btn-secondary" data-action="open-display-settings" data-id="${id}">Display &amp; Color…</button>
        ${opticalReady
          ? (hasDisc
            ? `<button class="btn btn-secondary" data-action="eject-runtime-optical" data-id="${id}">Eject Disc</button>`
            : `<button class="btn btn-secondary" data-action="insert-runtime-optical" data-id="${id}">Insert Disc…</button>`)
          : ""}
        ${transientDiscAttached ? `<button class="btn btn-secondary" data-action="detach-transient-sheepstation-disc" data-id="${id}">Detach SheepStation Disc</button>` : ""}
        ${canWorkDisk ? `<button class="btn btn-secondary" data-action="${workDiskVolume(vm.id) ? "open-work-disk-settings" : "work-disk-attach"}" data-id="${id}">Work Disk…</button>` : ""}
        <button class="btn btn-secondary" data-action="capture-sdl3-screenshot" data-id="${id}">Screenshot</button>
        ${opticalReady ? `<button class="btn btn-secondary" data-action="insert-software-folder" data-id="${id}">Insert Folder…</button>` : ""}
      </div>
    </section>
    ${snapshotsHtml}`;
}

export function renderLibrary(): string {
  const previewNotice = import.meta.env.VITE_SILICONSHEEP_UI_TEST === "1"
    ? `<aside class="ui-preview-notice" role="note"><strong>UI preview build.</strong> File choosers are simulated here. Use the desktop build to select files.</aside>` : "";
  if (store.libraryLoadError) return `${previewNotice}${renderErrorBanner()}${renderLibraryLoadError(store.libraryLoadError)}`;
  const visibleVms = store.visibleLibraryMacs();
  const countLabel = visibleVms.length === store.vms.length ? `${store.vms.length}` : `${visibleVms.length} of ${store.vms.length}`;
  const hasActiveFilter = Boolean(store.libraryQuery.trim()) || store.libraryTargetFilter !== "all";
  const selected = visibleVms.find((vm) => vm.id === store.selectedVmId) ?? visibleVms[0];
  store.selectedVmId = selected?.id ?? null;
  ensurePrefsLoaded();
  // Every Mac is noted on every render, so a phase change is seen even while another is selected.
  const finished = new Set(store.vms.filter((vm) => vm.machine_target === "newworld"
    && installJustFinished(vm.id, newWorldInstallPhase(vm), store.runningVmIds.has(vm.id))).map((vm) => vm.id));
  const recovery = selected?.machine_target === "newworld" && (newWorldInstallPhase(selected) !== "installed" || finished.has(selected.id)) ? renderInstallCallout({
    os93Setup: selected.os93_setup,
    phase: newWorldInstallPhase(selected),
    vmId: selected.id,
    running: store.runningVmIds.has(selected.id),
    imported: selected.system_disk_import != null,
    separateInstaller: selected.storage_topology === "native-separate-v1",
    failureDetail: selected.newworld_boot_detail,
  }) : "";
  return `
    ${previewNotice}
    ${store.vms.length === 0 && store.emulatorUnavailable ? "" : renderErrorBanner()}
    ${selected ? shutdownStallNoticeFor(selected.id, selected.name, "library") : ""}
    ${selected ? hangWatchNoticeFor(selected, "library") : ""}
    <div class="cc-master-detail">
      <div class="cc-sidebar">
        <div class="cc-sidebar__header"><strong>Macs</strong><span class="library-count">${countLabel}<span class="ss-sr-only"> Macs</span></span></div>
        ${store.vms.length ? `<div class="library-controls" role="search" aria-label="Filter and sort Macs">
          <label class="ss-sr-only" for="library-search">Search Macs</label>
          <input class="input library-controls__search" id="library-search" type="search" placeholder="Search Macs" value="${escapeAttr(store.libraryQuery)}" />
          <select class="input library-controls__select" id="library-filter" aria-label="Filter Macs">
            <option value="all" ${store.libraryTargetFilter === "all" ? "selected" : ""}>All</option>
            <option value="newworld" ${store.libraryTargetFilter === "newworld" ? "selected" : ""}>Mac OS 9.2.2</option>
            <option value="oldworld" ${store.libraryTargetFilter === "oldworld" ? "selected" : ""}>System 7–9.0.4</option>
            <option value="running" ${store.libraryTargetFilter === "running" ? "selected" : ""}>Running</option>
          </select>
          <select class="input library-controls__select" id="library-sort" aria-label="Sort Macs">
            <option value="default" ${store.librarySortOrder === "default" ? "selected" : ""}>Default Order</option>
            <option value="name-asc" ${store.librarySortOrder === "name-asc" ? "selected" : ""}>Name (A–Z)</option>
            <option value="name-desc" ${store.librarySortOrder === "name-desc" ? "selected" : ""}>Name (Z–A)</option>
            <option value="recent" ${store.librarySortOrder === "recent" ? "selected" : ""}>Last Started</option>
            <option value="running" ${store.librarySortOrder === "running" ? "selected" : ""}>Running First</option>
          </select>
        </div>` : ""}
        <div class="cc-list" ${visibleVms.length ? 'role="listbox" aria-label="Macs"' : 'aria-label="Empty Mac List"'}>
          ${visibleVms.length
            ? visibleVms.map(renderVmRow).join("")
            : hasActiveFilter
              ? `<div class="empty-state library-filter-empty" role="status"><p>No matching Macs.</p><button class="btn btn-secondary btn-sm" data-action="clear-library-filter">Clear Filter</button></div>`
              : store.emulatorUnavailable ? renderFirstRunSetup() : renderEmptyState()}
        </div>
        ${recovery.trim() ? `<div class="library-recovery">${recovery}</div>` : ""}
      </div>
      <div class="cc-detail${selected && store.runningVmIds.has(selected.id) ? " cc-detail--running" : ""}" data-scroll-key="${selected ? escapeAttr(selected.id) : ""}">
        <div class="cc-toolbar" role="toolbar" aria-label="Library tools"><button class="btn btn-secondary" data-action="wizard"${blockedWhenNoEngine()}>New Mac…</button></div>
        ${renderDetailPane()}
        <div class="library-utilities" role="toolbar" aria-label="Library utilities">
          ${store.developerToolsEnabled ? '<button class="btn btn-secondary" data-action="open-runs" title="Host-wide emulator diagnostics">Host Runs…</button>' : ""}
          <div class="library-utilities__row">
            ${selected ? `<button class="btn btn-secondary" data-action="vm-actions" data-id="${escapeAttr(selected.id)}" data-name="${escapeAttr(selected.name)}" aria-haspopup="menu" aria-expanded="false" aria-controls="context-menu">Actions<span class="menu-caret" aria-hidden="true"><svg viewBox="0 0 10 6" fill="none"><path d="m1 1 4 4 4-4" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg></span></button>` : ""}
            <button class="btn btn-secondary" data-action="show-help">Help</button>
          </div>
        </div>
      </div>
    </div>`;
}

export function bindLibraryEvents(
  onShowContextMenu: (e: MouseEvent, vmId: string, vmName: string) => void,
): void {
  document.getElementById("library-search")?.addEventListener("input", (event) => {
    store.libraryQuery = (event.currentTarget as HTMLInputElement).value;
    store.requestRender();
  });
  document.getElementById("library-filter")?.addEventListener("change", (event) => {
    store.libraryTargetFilter = (event.currentTarget as HTMLSelectElement).value as LibraryTargetFilter;
    store.requestRender();
  });
  document.getElementById("library-sort")?.addEventListener("change", (event) => {
    store.librarySortOrder = (event.currentTarget as HTMLSelectElement).value as LibrarySortOrder;
    store.requestRender();
  });

  document.querySelectorAll(".vm-row").forEach((el) => {
    el.addEventListener("keydown", (e) => {
      const ke = e as KeyboardEvent;
      const row = el as HTMLElement;
      if (ke.key === "ArrowDown" || ke.key === "ArrowUp") {
        ke.preventDefault();
        const rows = Array.from(document.querySelectorAll(".vm-row"));
        const idx = rows.indexOf(row);
        const next = ke.key === "ArrowDown" ? rows[idx + 1] : rows[idx - 1];
        if (next) {
          (next as HTMLElement).focus();
          (next as HTMLElement).click();
        }
      } else if (ke.key === "Enter") {
        ke.preventDefault();
        const vmId = row.dataset.id;
        if (vmId) store.hooks.triggerVmAction(store.runningVmIds.has(vmId) ? "show-vm" : "launch", vmId);
      }
    });

    el.addEventListener("dblclick", (e) => {
      const row = e.currentTarget as HTMLElement;
      const vmId = row.dataset.id;
      if (vmId) store.hooks.triggerVmAction(store.runningVmIds.has(vmId) ? "show-vm" : "launch", vmId);
    });

    el.addEventListener("contextmenu", (e) => {
      e.preventDefault();
      const row = el as HTMLElement;
      const vmId = row.dataset.id;
      const vmName = row.dataset.name;
      if (!vmId) return;
      onShowContextMenu(e as MouseEvent, vmId, vmName || "this Mac");
    });
  });
}
