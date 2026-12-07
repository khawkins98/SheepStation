import { GUEST_VM_ENV_KEYS } from "../settings/guest-vm-choice.ts";

/**
 * Allowlist of per-VM diagnostic environment overrides persisted in WebKit
 * localStorage (`siliconsheep.debug-env.<vmId>`) and forwarded to `launch_vm`.
 *
 * Technical: Guest Virtual Memory (`GUEST_VM_ENV_KEYS`) is deliberately excluded
 * because the Mac's manifest owns that setting (#2503). `NS_NEWWORLD_RESTART`
 * is also excluded (#3360 Stage 3) so stale localStorage entries cannot disable
 * same-PID Restart after exit-75 relaunch retirement.
 * Plain terms: only safe diagnostic switches listed here reach the emulator.
 */
export const DEBUG_ENV_KEYS = [
  "NS_JIT_VERIFY", "NS_JIT_NO_CHAIN", "NS_JIT_NO_ROM", "NS_USE_JIT",
  "NS_JIT_TRACE_RING", "NS_JIT_DIAG_LOG", "NS_JIT_WATCH_ADDR", "NS_JIT_SKIP_OPC",
  "NS_INPUT_LOCKOUT", "NS_VNC_INPUT_TRACE", "NS_JIT_PROFILE", "NS_UI_DUMP_DIR",
  // Foreground reads require their separate Process Manager ownership opt-in.
  "NS_UI_FOREGROUND_SNAPSHOT",
] as const;

export type DebugEnvKey = (typeof DEBUG_ENV_KEYS)[number];
export type DebugEnvStorage = Pick<Storage, "getItem" | "setItem">;

export const VM_DEBUG_ENV_UPDATED_EVENT = "vm-debug-env-updated";

export interface DebugEnvUpdatedPayload {
  id?: string;
  values?: Record<string, string>;
}

function defaultStorage(): DebugEnvStorage | undefined {
  return typeof globalThis.localStorage !== "undefined" ? globalThis.localStorage : undefined;
}

export function debugEnvStorageKey(vmId: string): string {
  return `siliconsheep.debug-env.${vmId}`;
}

export function readStoredDebugEnvRecord(
  vmId: string,
  storage: Pick<Storage, "getItem"> | undefined = defaultStorage(),
): Record<string, unknown> | null {
  try {
    return JSON.parse(storage?.getItem(debugEnvStorageKey(vmId)) || "{}") as Record<string, unknown>;
  } catch {
    return null;
  }
}

export function filterDebugEnvVars(
  parsed: Record<string, unknown> | null | undefined,
): Record<string, string> {
  if (!parsed) return {};
  return Object.fromEntries(
    DEBUG_ENV_KEYS.flatMap((key) =>
      typeof parsed[key] === "string" && parsed[key] !== "" ? [[key, parsed[key] as string]] : []
    ),
  );
}

export function readDebugEnvVars(
  vmId: string,
  storage: Pick<Storage, "getItem"> | undefined = defaultStorage(),
): Record<string, string> {
  return filterDebugEnvVars(readStoredDebugEnvRecord(vmId, storage));
}

/**
 * Persist sanitized diagnostic variables for `vmId`, preserving any unmigrated legacy
 * Virtual Memory pair (#2503) so neither Diagnostics nor Inspector drops it prematurely.
 */
export function writeDebugEnvVars(
  vmId: string,
  values: Record<string, unknown>,
  storage: DebugEnvStorage | undefined = defaultStorage(),
): Record<string, string> {
  const safe = filterDebugEnvVars(values);
  try {
    const stored = readStoredDebugEnvRecord(vmId, storage);
    const legacy = Object.fromEntries(
      GUEST_VM_ENV_KEYS.flatMap((key) => {
        const value = stored?.[key];
        return typeof value === "string" ? [[key, value]] : [];
      }),
    );
    storage?.setItem(debugEnvStorageKey(vmId), JSON.stringify({ ...safe, ...legacy }));
  } catch {
    // The in-memory copy and Tauri event still keep the active session synchronized.
  }
  return safe;
}

/** Update a single allowed diagnostic variable while keeping sibling keys and legacy pairs intact. */
export function updateDebugEnvVar(
  vmId: string,
  key: DebugEnvKey,
  value: string,
  storage: DebugEnvStorage | undefined = defaultStorage(),
): Record<string, string> {
  const next = { ...readDebugEnvVars(vmId, storage) };
  if (value) {
    next[key] = value;
  } else {
    delete next[key];
  }
  return writeDebugEnvVars(vmId, next, storage);
}
