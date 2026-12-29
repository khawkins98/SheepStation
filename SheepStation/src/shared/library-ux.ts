/**
 * Library search, filter, sort, launch-recovery banner actions, and pre-launch media health UI.
 *
 * Design references (no code copied):
 * - OpenEmu/OpenEmu (`LibraryController.swift`, `BSD-3-Clause`): live search/filter/sort over
 *   the library collection without mutating the underlying stored list.
 * - utmapp/UTM (`Apache-2.0`) & insidegui/VirtualBuddy (`BSD-2-Clause`): pre-launch media health
 *   indicator on the selected Mac detail pane and direct bug-report escalation from recovery.
 */
import type { VmProfile } from "./ipc-types.ts";
import { escapeAttr, escapeHtml } from "./escape.ts";
import { machineTargetSummary } from "./vm-state.ts";

export type LibraryTargetFilter = "all" | "newworld" | "oldworld" | "running";
export type LibrarySortOrder = "default" | "name-asc" | "name-desc" | "recent" | "running";

export interface LibraryFilterOptions {
  query: string;
  targetFilter: LibraryTargetFilter;
  sortOrder: LibrarySortOrder;
  runningVmIds: ReadonlySet<string>;
}

function macTimestamp(vm: VmProfile): number {
  const raw = vm.last_booted || vm.created_at || "";
  if (!raw) return 0;
  const parsed = Date.parse(raw);
  return Number.isFinite(parsed) ? parsed : 0;
}

/**
 * Filter and sort Macs for display without mutating `vms`.
 */
export function filterAndSortMacs(
  vms: readonly VmProfile[],
  options: LibraryFilterOptions,
): VmProfile[] {
  const words = options.query.trim().normalize("NFC").toLowerCase().split(/\s+/).filter(Boolean);
  const filtered = vms.filter((vm) => {
    if (options.targetFilter === "newworld" && vm.machine_target !== "newworld") return false;
    if (options.targetFilter === "oldworld" && vm.machine_target !== "oldworld") return false;
    if (options.targetFilter === "running" && !options.runningVmIds.has(vm.id)) return false;
    if (!words.length) return true;
    const haystack = [
      vm.name,
      vm.os_version || "",
      machineTargetSummary(vm),
      vm.description || "",
    ].join(" ").normalize("NFC").toLowerCase();
    return words.every((word) => haystack.includes(word));
  });

  if (options.sortOrder === "default") return [...filtered];
  const sorted = [...filtered];
  sorted.sort((a, b) => {
    if (options.sortOrder === "name-asc") {
      return a.name.localeCompare(b.name, undefined, { sensitivity: "base" });
    }
    if (options.sortOrder === "name-desc") {
      return b.name.localeCompare(a.name, undefined, { sensitivity: "base" });
    }
    if (options.sortOrder === "recent") {
      const diff = macTimestamp(b) - macTimestamp(a);
      return diff !== 0 ? diff : a.name.localeCompare(b.name, undefined, { sensitivity: "base" });
    }
    const aRunning = options.runningVmIds.has(a.id) ? 1 : 0;
    const bRunning = options.runningVmIds.has(b.id) ? 1 : 0;
    if (bRunning !== aRunning) return bRunning - aRunning;
    return a.name.localeCompare(b.name, undefined, { sensitivity: "base" });
  });
  return sorted;
}

export interface LaunchRecoveryBannerInput {
  errorBanner: string | null;
  errorBannerVmId: string | null;
  errorMacName?: string;
  selectedVmId: string | null;
  emulatorUnavailable: boolean;
  buildGuideUrl: string;
}

/**
 * Render the Library's `#launch-recovery` error banner, including `Create Bug Report…`
 * alongside `Retry Start` and `Review Media` whenever `errorBanner` is shown.
 */
export function renderLaunchRecoveryBanner(input: LaunchRecoveryBannerInput): string {
  const { errorBanner, errorBannerVmId, selectedVmId, emulatorUnavailable, buildGuideUrl } = input;
  if (!errorBanner) return "";
  // A timeout can remove the failed Mac from the Running filter. Keep its
  // explanation visible, but require a deliberate reveal before offering Retry.
  const otherMac = errorBannerVmId && errorBannerVmId !== selectedVmId;
  const reportVmId = otherMac ? null : errorBannerVmId || selectedVmId;
  return `<div class="error-banner" id="launch-recovery" role="region" aria-label="Launch recovery" tabindex="-1">
      <span>${escapeHtml(errorBanner)}</span>
      <span class="error-banner__actions">
        ${emulatorUnavailable ? `<button class="btn btn-primary btn-sm" data-action="choose-emulator">Choose SheepShaver…</button>
        <a class="btn btn-secondary btn-sm" href="${escapeAttr(buildGuideUrl)}" target="_blank" rel="noopener noreferrer">How to Build SheepShaver</a>
        <button class="btn btn-secondary btn-sm" data-action="show-help">Help</button>` : ""}
        ${otherMac && input.errorMacName ? `<button class="btn btn-secondary btn-sm" data-action="show-recovery-mac" data-id="${escapeAttr(errorBannerVmId)}">Show “${escapeHtml(input.errorMacName)}”</button>` : ""}
        ${errorBannerVmId && !otherMac ? `<button class="btn btn-secondary btn-sm" data-action="launch" data-id="${escapeAttr(errorBannerVmId)}">Retry Start</button>
        <button class="btn btn-secondary btn-sm" data-action="open-storage-recovery" data-id="${escapeAttr(errorBannerVmId)}">Review Media</button>` : ""}
        ${reportVmId ? `<button class="btn btn-secondary btn-sm" data-action="bug-report" data-id="${escapeAttr(reportVmId)}">Create Bug Report…</button>
        <button class="btn btn-secondary btn-sm" data-action="copy-bug-summary" data-id="${escapeAttr(reportVmId)}">Copy Summary</button>` : ""}
      </span>
    </div>`;
}

export type MediaHealthStatus = "healthy" | "warning" | "error";
export type MediaHealthIssueKind = "missing" | "read-only" | "unwritable" | "shared";

export interface MediaHealthIssue {
  kind: MediaHealthIssueKind;
  role: string;
  path: string;
  detail: string;
}

export interface MediaHealthSummary {
  status: MediaHealthStatus;
  issues: MediaHealthIssue[];
}

/**
 * Combine synchronous profile hints (such as `shared_disk_warning` or an unconfigured boot disk)
 * with the backend's fast metadata check without inventing issues before IPC resolves.
 */
export function mergeProfileMediaHealth(
  vm: VmProfile,
  backendHealth: MediaHealthSummary | null | undefined,
): MediaHealthSummary | null {
  const issues: MediaHealthIssue[] = backendHealth ? [...backendHealth.issues] : [];
  if (
    vm.shared_disk_warning
    && !issues.some((issue) => issue.kind === "shared" && issue.detail === vm.shared_disk_warning)
  ) {
    issues.push({
      kind: "shared",
      role: "Shared disk",
      path: vm.system_disk || vm.disk_paths[0] || "",
      detail: vm.shared_disk_warning,
    });
  }
  if (!backendHealth && issues.length === 0) return null;
  const hasError = issues.some(
    (issue) => issue.kind === "missing" || issue.kind === "read-only" || issue.kind === "unwritable",
  );
  return {
    status: hasError ? "error" : issues.length > 0 ? "warning" : "healthy",
    issues,
  };
}

function issueHeading(issue: MediaHealthIssue): string {
  switch (issue.kind) {
    case "missing":
      return "Missing media";
    case "read-only":
      return "Read-only media";
    case "unwritable":
      return "Unwritable media";
    case "shared":
      return "Shared media";
  }
}

export function renderMediaHealthBadge(
  health: MediaHealthSummary | null | undefined,
  vmId: string,
): string {
  if (!health) return "";
  if (health.status === "healthy" || health.issues.length === 0) {
    return `<div class="media-health media-health--healthy" data-media-health="healthy" role="status">
      <span class="media-health__badge">Media ready</span>
    </div>`;
  }
  const primary = health.issues[0];
  const extraCount = health.issues.length - 1;
  return `<div class="media-health media-health--${escapeAttr(health.status)}" data-media-health="${escapeAttr(health.status)}" role="status">
    <strong class="media-health__badge">${escapeHtml(issueHeading(primary))}${extraCount > 0 ? ` (+${extraCount})` : ""}</strong>
    <p class="media-health__detail">${escapeHtml(primary.detail)}</p>
    <button class="btn btn-secondary btn-sm" data-action="open-storage-recovery" data-id="${escapeAttr(vmId)}">Review Media</button>
  </div>`;
}
