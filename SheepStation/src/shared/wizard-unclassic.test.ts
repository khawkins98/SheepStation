import { describe, expect, it } from "vitest";
import { setupCanRevisit, setupStepMove, setupStepOrder } from "./wizard-chrome.ts";
import { offersUnclassic, unclassicStep, wantsUnclassic } from "./wizard-unclassic.ts";

const fresh = {
  machineTarget: "newworld", targetDiskMode: "create", osTarget: "macos922",
  romOverride: false, kit: "ready" as const, installUnclassic: true,
};

describe("New Mac Linux apps", () => {
  it("adds a reversible step between naming and review", () => {
    expect(setupStepOrder(false, true)).toEqual([0, 6, 2, 4, 5, 3]);
    expect(setupStepMove(false, 4, 1, true)).toBe(5);
    expect(setupStepMove(false, 5, 1, true)).toBe(3);
    expect(setupStepMove(false, 3, -1, true)).toBe(5);
    expect(setupCanRevisit(false, 3, 5, true)).toBe(true);
    expect(setupCanRevisit(false, 5, 3, true)).toBe(false);
    expect(setupCanRevisit(false, 3, 5)).toBe(false);
    expect(setupStepOrder(true, true)).toEqual([0, 6, 1, 2, 4, 3]);
  });

  it("explains the name, lazy startup, and persistent storage even without a usable kit", () => {
    for (const kit of ["ready", "unavailable"] as const) {
      const html = unclassicStep({ ...fresh, kit });
      expect(html).toContain("Apple’s Classic");
      expect(html).toContain("<summary>Learn more about UnClassic</summary>");
      expect(html).toContain("Firefox and Geany");
      expect(html).toContain("Debian 13");
      expect(html).toContain("Software Center");
      expect(html).toContain("UnClassic volume");
      expect(html).toContain("starts lazily when you open a Linux app");
      expect(html).not.toContain("Gallery");
      expect(html).not.toContain("AbiWord");
      expect(html).not.toContain("Mousepad");
    }
  });

  it("shows a real checked checkbox and honors opting out", () => {
    expect(wantsUnclassic(fresh)).toBe(true);
    expect(unclassicStep(fresh)).toContain("Select Firefox or Geany and press Return");
    expect(unclassicStep(fresh)).toMatch(/id="wizard-unclassic"[^>]+checked/);
    expect(unclassicStep(fresh)).toContain("Sharing starts off");
    expect(unclassicStep(fresh)).toContain("Mac HFS volumes are not shared into Linux");
    expect(unclassicStep(fresh)).not.toContain("UnClassic Apps");
    expect(unclassicStep(fresh)).not.toContain("share a Mac volume");
    const skipped = { ...fresh, installUnclassic: false };
    expect(offersUnclassic(skipped)).toBe(true);
    expect(wantsUnclassic(skipped)).toBe(false);
    expect(unclassicStep(skipped)).not.toContain("checked");
  });

  it("rejects stale intent when a user changes the setup method", () => {
    for (const change of [{ kit: "absent" as const }, { machineTarget: "oldworld" },
      { targetDiskMode: "existing" }, { osTarget: "macos921" }, { romOverride: true }]) {
      const setup = { ...fresh, ...change };
      expect(offersUnclassic(setup)).toBe(false);
      expect(wantsUnclassic(setup)).toBe(false);
    }
    const broken = { ...fresh, kit: "unavailable" as const };
    expect(offersUnclassic(broken)).toBe(true);
    expect(wantsUnclassic(broken)).toBe(false);
    expect(unclassicStep(broken)).toContain("disabled");
  });
});
