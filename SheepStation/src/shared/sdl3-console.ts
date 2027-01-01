import { installedOsLabel } from "./os93-setup.ts";
import type { StoredConsoleWindowState } from "./console-window-state.ts";
import { formatConsoleWindowTitle } from "./front-app.ts";
import type { McpControlStatus, VmProfile } from "./ipc-types.ts";

const SDL3_STAGEABLE_EXTENSIONS = new Set([
  ".dsk",
  ".img",
  ".hfv",
  ".image",
  ".iso",
  ".toast",
  ".cdr",
  ".dmg",
  ".sit",
  ".sitx",
  ".hqx",
  ".bin",
  ".cpt",
  ".sea",
  ".zip",
  ".smi",
]);

export function isSdl3StageablePath(path: string): boolean {
  const normalized = path.trim();
  if (!normalized || normalized.endsWith("/")) return false;
  const slash = Math.max(normalized.lastIndexOf("/"), normalized.lastIndexOf("\\"));
  const base = slash >= 0 ? normalized.slice(slash + 1) : normalized;
  const dot = base.lastIndexOf(".");
  if (dot <= 0) return false;
  return SDL3_STAGEABLE_EXTENSIONS.has(base.slice(dot).toLowerCase());
}

/**
 * Partition native SDL3 window drops between optical/software staging (disk images
 * and Mac OS archives) and Work Disk file copying (ordinary host files and folders).
 */
export function partitionSdl3DroppedPaths(paths: readonly string[]): {
  stageable: string[];
  volumeFiles: string[];
} {
  const stageable: string[] = [];
  const volumeFiles: string[] = [];
  for (const raw of paths) {
    const trimmed = raw.trim();
    if (!trimmed) continue;
    if (isSdl3StageablePath(trimmed)) {
      stageable.push(trimmed);
    } else {
      volumeFiles.push(trimmed);
    }
  }
  return { stageable, volumeFiles };
}

/**
 * Which ordinary dropped file to stage as a one-file disc when the Mac has no writable volume.
 *
 * The Mac has one optical drive and inserting needs an empty tray, so at most ONE item can
 * arrive this way per drop: the first ordinary file, and none at all when the same drop also
 * carried a disc image or archive (those are inserted first and occupy the drive). Everything
 * else is reported as skipped rather than built into discs that could never be inserted.
 */
export function planSdl3NoWorkDiskDrop(stageable: readonly string[], volumeFiles: readonly string[]): {
  insert: string | null;
  skipped: number;
} {
  if (stageable.length > 0 || volumeFiles.length === 0) {
    return { insert: null, skipped: volumeFiles.length };
  }
  return { insert: volumeFiles[0], skipped: volumeFiles.length - 1 };
}

export function sdl3WindowFramePayload(plan: {
  width: number;
  height: number;
  x?: number | null;
  y?: number | null;
}): {
  x: number;
  y: number;
  width: number;
  height: number;
  setPos: boolean;
} {
  if (typeof plan.x === "number" && typeof plan.y === "number") {
    return {
      x: Math.round(plan.x),
      y: Math.round(plan.y),
      width: Math.round(plan.width),
      height: Math.round(plan.height),
      setPos: true,
    };
  }
  return {
    x: 0,
    y: 0,
    width: Math.round(plan.width),
    height: Math.round(plan.height),
    setPos: false,
  };
}

export function buildRestoredConsoleWindowState(
  saved: Pick<StoredConsoleWindowState, "x" | "y">,
  plan: { width: number; height: number; x?: number | null; y?: number | null },
  fullscreen: boolean,
): StoredConsoleWindowState {
  const payload = sdl3WindowFramePayload(plan);
  return {
    version: 2,
    x: payload.setPos ? payload.x : Math.round(saved.x),
    y: payload.setPos ? payload.y : Math.round(saved.y),
    width: payload.width,
    height: payload.height,
    fullscreen,
  };
}

export interface Sdl3ChromeOpenMac {
  id: string;
  name: string;
}

export interface Sdl3ChromeState {
  vm_id: string;
  mac_name: string;
  os_version?: string | null;
  resolution_locked: boolean;
  host_muted: boolean;
  mouse_grabbed: boolean;
  fullscreen: boolean;
  seamless: boolean;
  can_restart: boolean;
  snapshot_busy: boolean;
  can_use_optical: boolean;
  has_disc: boolean;
  optical_label: string | null;
  optical_reason: string | null;
  guest_tools_enabled: boolean;
  guest_tools_update_available: boolean;
  guest_tools_reason: string | null;
  can_use_writable_volumes: boolean;
  has_work_disk: boolean;
  work_disk_on_the_mac: boolean;
  work_disk_reason: string | null;
  shared_folder_reason: string | null;
  resolution_label: string;
  open_macs: Sdl3ChromeOpenMac[];
}

export function dockOsVersionForVm(
  vm: Pick<VmProfile, "machine_target" | "os_version">,
  upgradeStatus?: { alreadyUpgraded: boolean; currentOsVersion: string } | null,
): string {
  if (
    upgradeStatus?.alreadyUpgraded
    && upgradeStatus.currentOsVersion
    && upgradeStatus.currentOsVersion !== "unknown"
  ) {
    return `SheepStation OS ${upgradeStatus.currentOsVersion}`;
  }
  const recorded = vm.os_version?.trim();
  if (recorded) return recorded;
  return vm.machine_target === "oldworld" ? "Mac OS 8" : "Mac OS 9";
}

export function buildSdl3ChromePayload(state: Sdl3ChromeState): string {
  return JSON.stringify(state);
}

export function parseSdl3CpuPercent(stats: string): number | null {
  const kv = stats.match(/(?:^|\s)cpu_pct=(\d+)/);
  if (kv) {
    return Math.max(0, Math.min(999, Number(kv[1])));
  }
  try {
    const parsed = JSON.parse(stats) as { cpu_pct?: unknown };
    if (typeof parsed.cpu_pct === "number" && Number.isFinite(parsed.cpu_pct)) {
      return Math.max(0, Math.min(999, Math.round(parsed.cpu_pct)));
    }
  } catch {
    // RPC_METHOD_GET_STATS emits key=value tokens.
  }
  return null;
}

export function parseSdl3PresentFrames(stats: string): number | null {
  const kv = stats.match(/(?:^|\s)present_frames=(\d+)/);
  if (kv) {
    const n = Number(kv[1]);
    return Number.isFinite(n) ? n : null;
  }
  try {
    const parsed = JSON.parse(stats) as { present_frames?: unknown };
    if (typeof parsed.present_frames === "number" && Number.isFinite(parsed.present_frames)) {
      return Math.max(0, Math.round(parsed.present_frames));
    }
  } catch {
    // RPC_METHOD_GET_STATS emits key=value tokens.
  }
  return null;
}

export function formatSdl3CpuLabel(cpuPct: number | null | undefined): string {
  if (typeof cpuPct === "number" && Number.isFinite(cpuPct)) {
    return `CPU ${Math.max(0, Math.min(999, Math.round(cpuPct)))}%`;
  }
  return "CPU --%";
}

export function formatSdl3WindowTitle(
  vm: Pick<VmProfile, "name" | "os_version">,
  frontApp: string | null | undefined,
  running: boolean,
  mcpControl?: Pick<McpControlStatus, "active" | "clientName" | "pausedByUser"> | null,
  installedStatus?: { currentOsVersion: string; alreadyUpgraded: boolean },
): string {
  const version = installedOsLabel(vm, installedStatus);
  const base = version ? `${version} — ${vm.name}` : vm.name;
  const titled = formatConsoleWindowTitle(base, frontApp, running);
  if (!running || !mcpControl || !(mcpControl.active || mcpControl.pausedByUser)) return titled;
  const tag = mcpControl.pausedByUser
    ? `[Remote Control Paused${mcpControl.clientName ? `: ${mcpControl.clientName}` : ""}]`
    : `[Remote Control: ${mcpControl.clientName}]`;
  return `${titled} ${tag}`;
}
