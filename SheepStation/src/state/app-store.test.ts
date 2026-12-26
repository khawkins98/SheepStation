import { describe, expect, it, vi } from "vitest";
import type { VmPoliciesDto } from "../shared/ipc-types.ts";
import { AppStore, shouldScrollActiveSectionOnRender } from "./app-store.ts";

function makeDto(helpText: string): VmPoliciesDto {
  return {
    ram: {
      sizes: [],
      baseUnavailableReason: null,
      helpText,
      requires256MbForArchChange: false,
      guestVm: {
        choice: "auto",
        onAvailable: true,
        onUnavailableReason: null,
        helpText: "VM help",
      },
    },
    architecture: {
      visible: true,
      effective: "coherent",
      choices: [],
      newclassicUnavailableReason: null,
      requires256MbForChange: false,
      snapshot: { visible: false, canRevert: false, canDelete: false, takenAt: null },
    },
  };
}

describe("AppStore (#98 4D / #98 6B)", () => {
  it("guards out-of-order refreshVmPolicies replies using per-Mac sequences", async () => {
    const store = new AppStore();
    store.currentView = "settings";
    store.selectedVmId = "mac-1";
    const render = vi.fn();
    store.hooks.render = render;

    let resolveFirst!: (v: VmPoliciesDto) => void;
    let resolveSecond!: (v: VmPoliciesDto) => void;
    const first = store.refreshVmPolicies(
      "mac-1",
      true,
      () => new Promise<VmPoliciesDto>((r) => { resolveFirst = r; }),
    );
    const second = store.refreshVmPolicies(
      "mac-1",
      true,
      () => new Promise<VmPoliciesDto>((r) => { resolveSecond = r; }),
    );

    resolveSecond(makeDto("newer policy"));
    await second;
    expect(store.vmPoliciesByVm.get("mac-1")?.ram.helpText).toBe("newer policy");
    expect(render).toHaveBeenCalledTimes(1);

    resolveFirst(makeDto("stale policy"));
    await first;
    expect(store.vmPoliciesByVm.get("mac-1")?.ram.helpText).toBe("newer policy");
    expect(render).toHaveBeenCalledTimes(1);
  });

  it("resets wizard state cleanly back to defaults", () => {
    const store = new AppStore();
    store.wizardState.vmName = "Custom Name";
    store.wizardState.ramMb = 512;
    store.resetWizardState();
    expect(store.wizardState.vmName).toBe("My Mac");
    expect(store.wizardState.ramMb).toBe(256);
  });

  it("scrolls active settings tab into view only on section switch, not background poll re-renders", () => {
    expect(shouldScrollActiveSectionOnRender("settings", "system-disk", "system-disk", "system-disk")).toBe(false);
    expect(shouldScrollActiveSectionOnRender("settings", "unclassic", "system-disk", "system-disk")).toBe(true);
    expect(shouldScrollActiveSectionOnRender("settings", null, "general", "general")).toBe(true);
    expect(shouldScrollActiveSectionOnRender("settings", "system-disk", "system-disk", "")).toBe(false);
    expect(shouldScrollActiveSectionOnRender("library", "system-disk", null, "system-disk")).toBe(false);
  });

  it("initializes per-VM console activity sets/maps, storage busy stack, close queue, and unified context-menu handle", () => {
    const store = new AppStore();
    expect(store.storageBusyStack).toEqual([]);
    expect(store.storageBusySuspendedCount).toBe(0);
    expect(store.storageBusy).toBeNull();
    expect(store.consoleActivityPollBusy).toBeInstanceOf(Set);
    expect(store.consoleActivityHoldUntil).toBeInstanceOf(Map);
    expect(store.sdl3CloseQueue).toEqual([]);
    expect(store.sdl3CloseDrainActive).toBe(false);
    expect(store.closeActiveContextMenu).toBeNull();
  });
});
