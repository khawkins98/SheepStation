/**
 * Fresh Install system disk size choice.
 *
 * The backend owns which sizes exist (`native_system_disk_choices`, vm.rs
 * NATIVE_SYSTEM_DISK_GIB_CHOICES) and refuses any other at create time. This module only renders
 * the choice and keeps a stale or unknown value from reaching the request: it falls back to the
 * default rather than sending a size the backend will refuse.
 *
 * The largest choice is the largest size that was installed onto and booted in testing, not a
 * known Mac OS limit. The copy says so, and points to the Work Disk for more room.
 */
import { escapeAttr } from "./escape.ts";

export const DEFAULT_SYSTEM_DISK_GIB = 4;
/** Used only until the backend answers; must match vm.rs NATIVE_SYSTEM_DISK_GIB_CHOICES. */
export const FALLBACK_SYSTEM_DISK_GIB_CHOICES: readonly number[] = [2, 4, 8, 16, 32];

/** Plain-language note shown beside the size menu. */
export function systemDiskSizeNote(choices: readonly number[]): string {
  const largest = choices.length ? Math.max(...choices) : DEFAULT_SYSTEM_DISK_GIB;
  return `The disk file starts small and grows only as Mac OS uses it. A larger disk leaves room for apps. ${largest} GiB is the largest size SheepStation has tested; for more space, add a Work Disk later.`;
}

/** A usable choice: the value if offered, else the default (or the first choice). */
export function normalizeSystemDiskGiB(value: unknown, choices: readonly number[]): number {
  const n = typeof value === "string" ? Number.parseInt(value, 10) : value;
  if (typeof n === "number" && choices.includes(n)) return n;
  if (choices.includes(DEFAULT_SYSTEM_DISK_GIB)) return DEFAULT_SYSTEM_DISK_GIB;
  return choices[0] ?? DEFAULT_SYSTEM_DISK_GIB;
}

/** Keep a backend-supplied list only if it is a non-empty list of positive integers. */
export function acceptSystemDiskChoices(value: unknown): readonly number[] {
  if (Array.isArray(value) && value.length && value.every((v) => Number.isInteger(v) && v > 0)) {
    return [...value].sort((a, b) => a - b);
  }
  return FALLBACK_SYSTEM_DISK_GIB_CHOICES;
}

export function systemDiskSizeOptions(choices: readonly number[], selected: number): string {
  return choices
    .map((g) => `<option value="${escapeAttr(String(g))}" ${g === selected ? "selected" : ""}>${g} GiB${g === DEFAULT_SYSTEM_DISK_GIB ? " (default)" : ""}</option>`)
    .join("");
}

/**
 * Swap the "System disk: …" capacity sentence the media preflight ends with for the one measured
 * for the chosen size. A detail without that sentence gets the summary appended.
 */
export function replaceCapacitySummary(detail: string, summary: string): string {
  const at = detail.indexOf("System disk:");
  return at >= 0 ? detail.slice(0, at) + summary : `${detail} ${summary}`.trim();
}
