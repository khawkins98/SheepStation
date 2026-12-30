import { nativeSystemTarget } from "./native-system-target.ts";

interface WizardTargetState {
  machineTarget: string;
  machineCapability?: "faithful" | "enhanced";
  osTarget: string;
  ramMb: number;
  screen: string;
}

const oldWorldPresets: Record<string, { name: string; ram: number; screen: string }> = {
  system7: { name: "System 7", ram: 64, screen: "win/640/480" },
  macos8: { name: "Mac OS 8", ram: 128, screen: "win/800/600" },
  macos86: { name: "Mac OS 8.6", ram: 256, screen: "win/1024/768" },
  macos9: { name: "Mac OS 9.0–9.0.4", ram: 256, screen: "win/1024/768" },
};

export function oldWorldTargetLabel(value: string): string {
  return oldWorldPresets[value]?.name ?? "Auto-detect on boot";
}

// A keyboard selection can commit without a click. Opening the menu alone must
// not reapply a preset and overwrite a custom memory choice.
export function bindWizardSystemTarget(select: HTMLSelectElement, state: WizardTargetState, render: () => void): void {
  select.addEventListener("change", () => changeWizardSystemTarget(state, select.value, render));
}

/** Apply the Mac Name selector and refresh its declared target immediately.
 * Native OS intent does not change the managed hardware configuration.
 */
export function changeWizardSystemTarget(state: WizardTargetState, value: string, render: () => void): void {
  state.osTarget = state.machineTarget === "newworld" ? nativeSystemTarget(value).id : value;
  if (state.machineTarget === "newworld") {
    if (state.osTarget !== "macos922" && state.machineCapability === "enhanced") {
      state.machineCapability = "faithful";
    }
    render();
    return;
  }
  const preset = oldWorldPresets[value];
  if (preset) {
    state.ramMb = preset.ram;
    state.screen = preset.screen;
    render();
  }
}
