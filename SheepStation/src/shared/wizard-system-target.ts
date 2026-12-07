import { nativeSystemTarget } from "./native-system-target.ts";

interface WizardTargetState {
  machineTarget: string;
  osTarget: string;
  ramMb: number;
  screen: string;
}

/** Apply the Review selector and refresh its declared target immediately.
 * Native OS intent does not change the managed hardware configuration.
 */
export function changeWizardSystemTarget(state: WizardTargetState, value: string, render: () => void): void {
  state.osTarget = state.machineTarget === "newworld" ? nativeSystemTarget(value).id : value;
  if (state.machineTarget === "newworld") {
    render();
    return;
  }
  const presets: Record<string, { ram: number; screen: string }> = {
    system7: { ram: 64, screen: "win/640/480" },
    macos8: { ram: 128, screen: "win/800/600" },
    macos86: { ram: 256, screen: "win/1024/768" },
    macos9: { ram: 256, screen: "win/1024/768" },
  };
  const preset = presets[value];
  if (preset) {
    state.ramMb = preset.ram;
    state.screen = preset.screen;
    render();
  }
}
