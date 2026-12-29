import { graphicsAdapterDisplayPolicy } from "../settings/pref-policy.ts";
import type { VmProfile } from "./ipc-types.ts";

export type GraphicsAdapter = "default" | "rage128" | "r100" | "sheepstation";
export const NEW_MAC_DEFAULT_GRAPHICS_ADAPTER: GraphicsAdapter = "sheepstation";

export function isGraphicsAdapter(value: unknown): value is GraphicsAdapter {
  return value === "default" || value === "rage128" || value === "r100" || value === "sheepstation";
}

/**
 * Resolve the active adapter for UI selection.
 *
 * Never infers "sheepstation" from `ati_graphics=false && r100_graphics=false` or an unset
 * Remember flag: only an explicit `graphics_adapter: "sheepstation"` record selects it.
 */
export function currentGraphicsAdapter(
  vm: Pick<VmProfile, "ati_graphics" | "r100_graphics" | "graphics_adapter" | "graphics_policy_version">,
): GraphicsAdapter {
  if (
    vm.graphics_adapter === "sheepstation"
    && !vm.ati_graphics
    && !vm.r100_graphics
    && (vm.graphics_policy_version === undefined || vm.graphics_policy_version >= 1)
  ) {
    return "sheepstation";
  }
  return vm.r100_graphics ? "r100" : vm.ati_graphics ? "rage128" : "default";
}
/**
 * Returns an actionable repair message when a profile's saved graphics fields conflict or name
 * an unknown adapter (for example after an older build rewrote legacy booleans without clearing
 * an unknown `graphics_adapter` key), or `null` when the record is consistent.
 */
export function graphicsAdapterRecordConflict(
  vm: Pick<
    VmProfile,
    "machine_target" | "ati_graphics" | "r100_graphics" | "graphics_adapter" | "graphics_policy_version"
  >,
): string | null {
  const ati = Boolean(vm.ati_graphics);
  const r100 = Boolean(vm.r100_graphics);
  if (ati && r100) {
    return "This Mac's saved graphics settings enable both ATI Rage 128 Pro and Radeon R100. Choose one adapter below to repair this Mac.";
  }
  const explicit = vm.graphics_adapter;
  if (explicit === undefined || explicit === null) {
    return null;
  }
  if (!isGraphicsAdapter(explicit)) {
    return `This Mac has an unrecognized graphics adapter ("${explicit}"). Choose a supported adapter below to repair this Mac.`;
  }
  if (vm.machine_target !== "newworld" && explicit !== "default") {
    return `This Old World Mac has an incompatible graphics adapter ("${explicit}"). Choose Standard Display to repair this Mac.`;
  }
  const policyVersion = vm.graphics_policy_version ?? 0;
  const matchesLegacyFlags =
    (explicit === "default" && !ati && !r100 && (vm.machine_target !== "newworld" || policyVersion >= 1))
    || (explicit === "sheepstation" && !ati && !r100 && policyVersion >= 1)
    || (explicit === "rage128" && ati && !r100)
    || (explicit === "r100" && !ati && r100);
  if (!matchesLegacyFlags) {
    return "This Mac's saved graphics adapter settings conflict (possibly modified by an older version of SheepStation). Choose an adapter below to repair this Mac.";
  }
  return null;
}

/**
 * SheepStation Display is the default adapter on new NewWorld Macs alongside deprecated
 * Standard Display, ATI Rage 128 Pro, and Radeon R100 choices in Mac Settings -> Display.
 * Legacy profiles with two false booleans never infer `"sheepstation"`, and `"r100"` stays
 * retention-only in this helper.
 */
export function offersSheepStationAdapter(
  _current?: GraphicsAdapter,
  _developerTools = false,
  _rawStoredAdapter?: string | null,
): boolean {
  return true;
}

export function wizardTargetSummary(
  osName: string,
  adapter: GraphicsAdapter = NEW_MAC_DEFAULT_GRAPHICS_ADAPTER,
): string {
  switch (adapter) {
    case "rage128":
      return `${osName} · ATI Rage 128 Pro Ps`;
    case "sheepstation":
      return `${osName} · SheepStation Display`;
    case "r100":
      return `${osName} · ATI Radeon R100`;
    case "default":
      return `${osName} · Standard Display`;
  }
}

export function wizardDisplaySummary(
  machineTarget: "oldworld" | "newworld" | "",
  screenFormatted: string,
  adapter: GraphicsAdapter = NEW_MAC_DEFAULT_GRAPHICS_ADAPTER,
): string {
  if (machineTarget !== "newworld") {
    return `Windowed ${screenFormatted}`;
  }
  const policy = graphicsAdapterDisplayPolicy(adapter);
  if (!policy.managesStartupResolution) {
    return adapter === "r100"
      ? "ATI Radeon R100 · fixed 640 × 480"
      : "ATI Rage 128 · choose the screen size in Mac OS Monitors";
  }
  // Mac OS 9.2.2 picks its own mode from the full list early in startup (1152×900 on a stock
  // installer CD and on an imported disk), so a bare size here is contradicted within a minute.
  return adapter === "sheepstation"
    ? `SheepStation Display · Opens at ${screenFormatted}; Mac OS may switch to a larger size`
    : `Standard Display · Windowed ${screenFormatted}`;
}
