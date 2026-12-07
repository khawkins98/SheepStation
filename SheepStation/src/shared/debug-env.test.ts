import { describe, expect, it } from "vitest";
import {
  DEBUG_ENV_KEYS,
  debugEnvStorageKey,
  filterDebugEnvVars,
  readDebugEnvVars,
  updateDebugEnvVar,
  writeDebugEnvVars,
} from "./debug-env";

function memoryStorage(initial: Record<string, string> = {}) {
  const store = new Map(Object.entries(initial));
  return {
    getItem: (key: string) => store.get(key) ?? null,
    setItem: (key: string, value: string) => { store.set(key, value); },
    raw: (key: string) => store.get(key) ?? null,
  };
}

describe("filterDebugEnvVars", () => {
  it("strips retired NS_NEWWORLD_RESTART while preserving console-lifecycle UI dump overlays", () => {
    expect(DEBUG_ENV_KEYS).not.toContain("NS_NEWWORLD_RESTART");
    const filtered = filterDebugEnvVars({
      NS_NEWWORLD_RESTART: "0",
      NS_UI_DUMP_DIR: "/tmp/console-lifecycle-ui",
      NS_UI_FOREGROUND_SNAPSHOT: "1",
    });
    expect(filtered).toEqual({
      NS_UI_DUMP_DIR: "/tmp/console-lifecycle-ui",
      NS_UI_FOREGROUND_SNAPSHOT: "1",
    });
  });

  it("strips empty, disallowed, and retired keys", () => {
    const filtered = filterDebugEnvVars({
      NS_NEWWORLD_RESTART: "1",
      NS_M18_GUEST_VM_OFF: "0",
      NS_UI_DUMP_DIR: "",
      UNLISTED_KEY: "1",
    });
    expect(filtered).toEqual({});
  });

  it("returns empty object for null/undefined input", () => {
    expect(filterDebugEnvVars(null)).toEqual({});
    expect(filterDebugEnvVars(undefined)).toEqual({});
  });

  it("persists and updates NS_JIT_PROFILE while preserving sibling debug keys and legacy VM pairs", () => {
    const storage = memoryStorage({
      [debugEnvStorageKey("mac-1")]: JSON.stringify({
        NS_JIT_VERIFY: "1",
        NS_M18_GUEST_VM_OFF: "0",
        NS_M18_VECTOR_LANE: "0",
      }),
    });

    expect(readDebugEnvVars("mac-1", storage)).toEqual({ NS_JIT_VERIFY: "1" });

    const enabled = updateDebugEnvVar("mac-1", "NS_JIT_PROFILE", "1", storage);
    expect(enabled).toEqual({ NS_JIT_VERIFY: "1", NS_JIT_PROFILE: "1" });
    expect(JSON.parse(storage.raw(debugEnvStorageKey("mac-1")) || "{}")).toEqual({
      NS_JIT_VERIFY: "1",
      NS_JIT_PROFILE: "1",
      NS_M18_GUEST_VM_OFF: "0",
      NS_M18_VECTOR_LANE: "0",
    });

    const cleared = updateDebugEnvVar("mac-1", "NS_JIT_PROFILE", "", storage);
    expect(cleared).toEqual({ NS_JIT_VERIFY: "1" });
    expect(JSON.parse(storage.raw(debugEnvStorageKey("mac-1")) || "{}")).toEqual({
      NS_JIT_VERIFY: "1",
      NS_M18_GUEST_VM_OFF: "0",
      NS_M18_VECTOR_LANE: "0",
    });

    const replaced = writeDebugEnvVars("mac-1", { NS_JIT_PROFILE: "1", BOGUS: "x" }, storage);
    expect(replaced).toEqual({ NS_JIT_PROFILE: "1" });
  });
});
