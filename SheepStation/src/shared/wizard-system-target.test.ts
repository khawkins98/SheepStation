import { describe, expect, it, vi } from "vitest";
import { nativeSystemTarget } from "./native-system-target.ts";
import { bindWizardSystemTarget, changeWizardSystemTarget, oldWorldTargetLabel } from "./wizard-system-target.ts";

describe("wizard target change event", () => {
  it("renders both native selections using changed intent without changing hardware and forces faithful on 9.2.1", () => {
    const state = {
      machineTarget: "newworld",
      machineCapability: "enhanced" as "faithful" | "enhanced",
      osTarget: "macos922",
      ramMb: 384,
      screen: "win/1024/768",
    };
    const rendered: string[] = [];
    const render = () => rendered.push(nativeSystemTarget(state.osTarget).name);
    changeWizardSystemTarget(state, "macos921", render);
    expect(state.machineCapability).toBe("faithful");
    changeWizardSystemTarget(state, "macos922", render);
    expect(rendered).toEqual(["Mac OS 9.2.1", "Mac OS 9.2.2"]);
    expect(state.ramMb).toBe(384);
    expect(state.screen).toBe("win/1024/768");
  });
  it("rejects unknown native intent before rendering or mutating state", () => {
    const state = { machineTarget: "newworld", osTarget: "macos922", ramMb: 256, screen: "win/800/600" };
    const render = vi.fn();
    expect(() => changeWizardSystemTarget(state, "macos9", render)).toThrow();
    expect(render).not.toHaveBeenCalled();
    expect(state.osTarget).toBe("macos922");
  });
  it("reviews the committed OldWorld choice even without a click", () => {
    const state = { machineTarget: "oldworld", osTarget: "macos8", ramMb: 512, screen: "win/800/600" };
    const select = Object.assign(new EventTarget(), { value: state.osTarget }) as HTMLSelectElement;
    const render = vi.fn();
    bindWizardSystemTarget(select, state, render);
    select.dispatchEvent(new Event("click"));
    expect(state.ramMb).toBe(512);
    select.value = "macos86";
    select.dispatchEvent(new Event("change"));
    expect(render).toHaveBeenCalledOnce();
    expect(state.ramMb).toBe(256);
    expect(oldWorldTargetLabel(state.osTarget)).toBe("Mac OS 8.6");
    select.value = "";
    select.dispatchEvent(new Event("change"));
    expect(oldWorldTargetLabel(state.osTarget)).toBe("Auto-detect on boot");
  });
  it("preserves every OldWorld preset and its render behavior", () => {
    for (const [value, ram, screen] of [
      ["system7", 64, "win/640/480"], ["macos8", 128, "win/800/600"],
      ["macos86", 256, "win/1024/768"], ["macos9", 256, "win/1024/768"],
    ] as const) {
      const state = { machineTarget: "oldworld", osTarget: "", ramMb: 384, screen: "win/800/600" };
      const render = vi.fn(() => expect(state).toMatchObject({ osTarget: value, ramMb: ram, screen }));
      changeWizardSystemTarget(state, value, render);
      expect(render).toHaveBeenCalledOnce();
    }
    const state = { machineTarget: "oldworld", osTarget: "macos9", ramMb: 384, screen: "win/800/600" };
    const render = vi.fn();
    changeWizardSystemTarget(state, "", render);
    expect(state).toMatchObject({ osTarget: "", ramMb: 384, screen: "win/800/600" });
    expect(render).not.toHaveBeenCalled();
  });
});
