/**
 * The currently-loaded VM's SheepShaver prefs, and read access to them.
 *
 * One VM's prefs at a time, matching how the Configuration window works. Extracted (#814) because
 * the settings renderer reads `getPref` 85 times and cannot move while the store it reads lives in
 * the module it is moving out of.
 *
 * ensurePrefsLoaded() deliberately stays in main.ts: it consults the current selection and triggers
 * a re-render, which are Library concerns rather than cache concerns.
 */
import { invoke } from "@tauri-apps/api/core";

export interface PrefEntry {
  key: string;
  value: string;
  comment: string | null;
}

let vmPrefs: PrefEntry[] = [];
let loadedFor: string | null = null;

export async function loadVmPrefs(id: string) {
  try {
    vmPrefs = (await invoke("get_vm_prefs", { id })) as PrefEntry[];
    loadedFor = id;
  } catch {
    vmPrefs = [];
    loadedFor = null;
  }
}

export function getPref(key: string): string {
  const entry = vmPrefs.find((e) => e.key === key);
  return entry?.value ?? "";
}

export function getPrefs(key: string): string[] {
  return vmPrefs.filter((e) => e.key === key).map((e) => e.value);
}

/** Which VM the cache currently holds, for the Library's load-on-selection check. */
export function prefsLoadedFor(): string | null {
  return loadedFor;
}

/**
 * Confirm the cache as belonging to `id`.
 *
 * Separate from loadVmPrefs because the Library re-checks the selection after the await: a load
 * that finishes after the user has moved on must not claim the cache for the VM it fetched.
 */
export function setPrefsLoadedFor(id: string | null): void {
  loadedFor = id;
}
