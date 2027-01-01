import bootIconUrl from "../assets/os-icons/boot.webp";
import system7IconUrl from "../assets/os-icons/system7.webp";
import macos8IconUrl from "../assets/os-icons/macos8.webp";
import macos9IconUrl from "../assets/os-icons/macos9.webp";
import os93IconUrl from "../assets/os-icons/os93.webp";
import { escapeAttr } from "./escape.ts";
import type { UpgradeDiscStatus, VmProfile } from "./ipc-types.ts";
import { installedOsLabel } from "./os93-setup.ts";

export type OsIconFamily = "os93" | "macos9" | "macos8" | "system7" | "boot";

const ICON_URLS: Record<OsIconFamily, string> = {
  os93: os93IconUrl,
  macos9: macos9IconUrl,
  macos8: macos8IconUrl,
  system7: system7IconUrl,
  boot: bootIconUrl,
};

/** Parse an OS label (e.g. "SheepStation OS 9.3 Beta 1", "Mac OS 9.2.2", "8.6", "7.5.5"). */
export function osIconFamilyFromLabel(raw: string | null | undefined): OsIconFamily | null {
  const text = (raw ?? "").trim().toLowerCase();
  if (!text) return null;
  if (text.includes("unknown")) return "boot";

  const match = text.match(/([789])\.(\d+)/);
  if (match) {
    const major = Number(match[1]);
    const minor = Number(match[2]);
    if (major === 9) return minor >= 3 ? "os93" : "macos9";
    if (major === 8) return "macos8";
    return "system7";
  }

  if (text.includes("os 9") || text === "9") return "macos9";
  if (text.includes("os 8") || text === "8") return "macos8";
  if (text.includes("system 7") || text.includes("os 7") || text === "7") return "system7";
  return null;
}

/** Resolve the compact-Mac OS icon for a Library Mac, matching verified OS truth. */
export function osIconFamilyForVm(
  vm: Pick<VmProfile, "os_version" | "machine_target">,
  upgradeStatus?: Pick<UpgradeDiscStatus, "currentOsVersion" | "alreadyUpgraded">,
): OsIconFamily {
  // Rely on installedOsLabel so an inspected downgrade/restore or unknown OS
  // overrides stale profile.os_version rather than over-claiming OS 9.3.
  const label = installedOsLabel(vm, upgradeStatus);
  const parsed = osIconFamilyFromLabel(label);
  if (parsed) return parsed;
  if (vm.machine_target === "oldworld") return "macos8";
  if (vm.machine_target === "newworld") return "macos9";
  return "boot";
}

export function osIconUrl(family: OsIconFamily): string {
  return ICON_URLS[family];
}

export function renderOsIcon(
  family: OsIconFamily,
  options: { className?: string; size?: number } = {},
): string {
  const cls = options.className ? ` class="${escapeAttr(options.className)}"` : "";
  const size = options.size ?? 36;
  return `<img${cls} src="${escapeAttr(ICON_URLS[family])}" width="${size}" height="${size}" alt="" aria-hidden="true" data-os-icon="${family}" />`;
}
