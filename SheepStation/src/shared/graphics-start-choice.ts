import { graphicsAdapterDisplayPolicy } from "../settings/pref-policy.ts";
import type { VmProfile } from "./ipc-types.ts";

export type GraphicsAdapter = "default" | "rage128" | "r100" | "sheepstation";
export const NEW_MAC_DEFAULT_GRAPHICS_ADAPTER: GraphicsAdapter = "sheepstation";

export interface GraphicsStartChoice { adapter: GraphicsAdapter; remember: boolean }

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

export function asksForGraphics(
  _vm: Pick<VmProfile, "machine_target" | "graphics_choice_remembered" | "hosted_opengl">,
): boolean {
  // The pre-start chooser modal is retired: new Macs default to SheepStation Display, and
  // deprecated adapters are changed manually in Mac Settings -> Display.
  return false;
}

export function renderGraphicsStartChoice(
  current: GraphicsAdapter,
  options?: { developerTools?: boolean; rawStoredAdapter?: string | null },
): string {
  const showSheepStation = offersSheepStationAdapter(
    current,
    options?.developerTools ?? false,
    options?.rawStoredAdapter,
  );
  const cards: Array<{ value: GraphicsAdapter; title: string; description: string; mark: string }> = [];
  if (showSheepStation) {
    cards.push({
      value: "sheepstation",
      title: "SheepStation Display",
      mark: "2D",
      description: "Default for new Mac OS 9.2.2 Macs. Accelerated 2D QuickDraw, desktop and widescreen resolutions, Follow Window Size, and optional Hosted OpenGL Preview via Guest Tools.",
    });
  }
  cards.push(
    { value: "default", title: "Standard Display (deprecated)", mark: "2D", description: "Deprecated compatibility option. Desktop and widescreen sizes without 2D QuickDraw acceleration or hardware 3D." },
    { value: "rage128", title: "ATI Rage 128 Pro (deprecated)", mark: "3D", description: "Deprecated compatibility option for software requiring ATI 3D. Uses the guest driver's fixed sizes and colour depths; rendering remains incomplete." },
  );
  // Retain an existing experimental choice rather than silently demoting it.
  if (current === "r100") cards.push({ value: "r100", title: "Keep Radeon R100", mark: "2D", description: "Deprecated experimental adapter. Fixed resolution; no qualified 3D support." });
  return `<fieldset class="graphics-start-options"><legend class="ss-sr-only">Graphics adapter</legend>${cards.map((c) => `
    <label class="graphics-start-option"><input type="radio" name="graphics-start-adapter" value="${c.value}" ${c.value === current ? "checked" : ""}>
      <span class="graphics-start-option__icon" aria-hidden="true">${c.mark}</span><span><strong>${c.title}</strong><span>${c.description}</span></span></label>`).join("")}</fieldset>
    <label class="graphics-start-remember"><input type="checkbox" id="graphics-start-remember">Remember for this Mac</label>
    <p class="ss-text-muted">You can change this in Mac Settings → Display while the Mac is shut down. Resolution changes will still ask for confirmation.</p>`;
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
  return adapter === "sheepstation"
    ? `SheepStation Display · Windowed ${screenFormatted}`
    : `Standard Display · Windowed ${screenFormatted}`;
}
