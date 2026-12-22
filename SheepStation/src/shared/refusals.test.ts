import { describe, expect, it } from "vitest";
import { REFUSALS, refusalText, type RefusalKey } from "./refusals.ts";
import vmState from "./vm-state.ts?raw";
import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import libraryViewTs from "../library/library-view.ts?raw";
import macSettingsTs from "../settings-window/mac-settings.ts?raw";
import consoleControllerTs from "../sdl3-console/console-controller.ts?raw";

const keys = Object.keys(REFUSALS) as RefusalKey[];

describe("refusal copy", () => {
  it("has entries to check", () => {
    expect(keys.length).toBeGreaterThan(0);
  });

  it("never ships a consequence without its mechanism", () => {
    // The whole rule. A plain sentence alone is a refusal that cannot be diagnosed; the
    // mechanism alone is what this section exists to stop shipping.
    for (const key of keys) {
      const { consequence, mechanism } = refusalText(key);
      expect(consequence.length, `${key} consequence`).toBeGreaterThan(20);
      expect(mechanism.length, `${key} mechanism`).toBeGreaterThan(20);
    }
  });

  it("keeps implementation nouns out of the plain sentence", () => {
    // These are the words that made the old copy unreadable. They belong in the mechanism
    // line, where a user who wants them can find them.
    const jargon = [
      "ATA device",
      "Native Separate Storage",
      "storage_topology",
      "framebuffer",
      "provision",
      "NDRV",
    ];
    for (const key of keys) {
      const { consequence } = refusalText(key);
      for (const word of jargon) {
        expect(consequence.toLowerCase(), `${key} consequence mentions "${word}"`)
          .not.toContain(word.toLowerCase());
      }
    }
  });

  it("names the guard expression each refusal fronts", () => {
    // Not decoration: it is what makes the consequence checkable against the code rather
    // than believed. Two drafts of this copy named the wrong mechanism.
    for (const key of keys) {
      expect(REFUSALS[key].guard.length, `${key} guard`).toBeGreaterThan(3);
    }
  });

  it("fronts guards that actually exist in the source", () => {
    // The check that would have caught both wrong-mechanism drafts. A guard nobody can find
    // is a refusal describing a rule the app does not have.
    const source = vmState + mainTs + libraryActionsTs + libraryViewTs + macSettingsTs + consoleControllerTs;
    const checkable: Array<[RefusalKey, string]> = [
      ["opticalOldWorld", 'machine_target !== "newworld"'],
      ["opticalNotInstalled", 'newWorldInstallPhase(vm) !== "installed"'],
      ["opticalExchangeDiskHolds", "vm.exchange_disk"],
    ];
    for (const [key, needle] of checkable) {
      expect(source, `${key} names a guard the source does not contain`).toContain(needle);
    }
  });

  it("does not blame the Work Disk for holding the optical connection", () => {
    // It is the Exchange disk that occupies the shared connection. The Work Disk takes no
    // drive at all -- coexisting with a disc is the measured point of that mechanism -- and
    // an earlier draft of this exact string blamed it anyway.
    const { consequence } = refusalText("opticalExchangeDiskHolds");
    expect(consequence).toContain("removable disk");
    expect(consequence.toLowerCase()).not.toContain("work disk");
    expect(REFUSALS.opticalExchangeDiskHolds.guard).toBe("vm.exchange_disk");
  });

  it("tells the user what to do instead, wherever there is something to do", () => {
    for (const key of ["opticalOldWorld", "opticalExchangeDiskHolds"] as const) {
      const { consequence } = refusalText(key);
      expect(consequence, `${key} offers no next step`).toMatch(/Open |Disconnect|create a new Mac/i);
    }
  });
});
