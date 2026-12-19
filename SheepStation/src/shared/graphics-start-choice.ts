import type { VmProfile } from "./ipc-types.ts";

export type GraphicsAdapter = "default" | "rage128" | "r100";
export interface GraphicsStartChoice { adapter: GraphicsAdapter; remember: boolean }
export function currentGraphicsAdapter(vm: Pick<VmProfile, "ati_graphics" | "r100_graphics">): GraphicsAdapter {
  return vm.r100_graphics ? "r100" : vm.ati_graphics ? "rage128" : "default";
}
export function asksForGraphics(vm: Pick<VmProfile, "machine_target" | "graphics_choice_remembered" | "hosted_opengl">): boolean {
  return vm.machine_target === "newworld" && vm.graphics_choice_remembered !== true && !vm.hosted_opengl;
}

export function renderGraphicsStartChoice(current: GraphicsAdapter): string {
  const cards: Array<{ value: GraphicsAdapter; title: string; description: string; mark: string }> = [
    { value: "default", title: "Standard Display", mark: "2D", description: "More desktop and widescreen sizes. For 2D applications and games; no hardware 3D acceleration." },
    { value: "rage128", title: "ATI Rage 128 Pro", mark: "3D", description: "For applications and games that need ATI 3D. Uses the guest driver's fixed sizes and colour depths; rendering remains incomplete." },
  ];
  // Retain an existing experimental choice rather than silently demoting it.
  // This does not promote a Standard or Rage128 Mac to the unqualified R100 path.
  if (current === "r100") cards.push({ value: "r100", title: "Keep Radeon R100", mark: "2D", description: "Your current experimental adapter. Fixed resolution; no qualified 3D support." });
  return `<fieldset class="graphics-start-options"><legend class="ss-sr-only">Graphics adapter</legend>${cards.map((c) => `
    <label class="graphics-start-option"><input type="radio" name="graphics-start-adapter" value="${c.value}" ${c.value === current ? "checked" : ""}>
      <span class="graphics-start-option__icon" aria-hidden="true">${c.mark}</span><span><strong>${c.title}</strong><span>${c.description}</span></span></label>`).join("")}</fieldset>
    <label class="graphics-start-remember"><input type="checkbox" id="graphics-start-remember">Remember for this Mac</label>
    <p class="ss-text-muted">You can change this in Mac Settings → Display while the Mac is shut down. Resolution changes will still ask for confirmation.</p>`;
}
