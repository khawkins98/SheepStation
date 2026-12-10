import { describe, expect, it } from "vitest";
import { canRestartMac, powerActions, primaryStopLabel } from "./power-actions.ts";

const newWorld = { machine_target: "newworld" };
const newClassic = { machine_target: "newworld", system_architecture: "newclassic" };
const oldWorld = { machine_target: "oldworld" };

/**
 * The Library offered New World Macs only Force Stop while the Console's power panel offered
 * the same Macs a clean Shut Down. `request_guest_shutdown` is not gated by generation, so
 * this was a routing gap rather than a capability one -- and it made the newer machine look
 * like it had lost the safe option. See the IA spec, section 3.7.
 */
describe("power actions", () => {
  it("offers a clean shutdown to all Macs", () => {
    for (const vm of [newWorld, newClassic, oldWorld]) {
      const actions = powerActions(vm, true).map((a) => a.action);
      expect(actions).toContain("stop");
    }
  });

  it("names the clean verb the same for both generations", () => {
    expect(primaryStopLabel(newWorld)).toBe("Shut Down");
    expect(primaryStopLabel(oldWorld)).toBe("Shut Down");
  });

  it("keeps force stop available, and always marks it destructive", () => {
    for (const vm of [newWorld, newClassic, oldWorld]) {
      const force = powerActions(vm, true).find((a) => a.action === "force-stop");
      expect(force).toBeDefined();
      expect(force?.danger).toBe(true);
    }
  });

  it("never marks Shut Down or Restart destructive", () => {
    for (const action of powerActions(newWorld, true).filter((a) => a.action !== "force-stop")) {
      expect(action.danger).toBe(false);
    }
  });

  it("offers Restart only where in-process Restart is supported (Coherent New World)", () => {
    expect(canRestartMac(newWorld)).toBe(true);
    expect(canRestartMac(newClassic)).toBe(false);
    expect(canRestartMac(oldWorld)).toBe(false);
    expect(powerActions(newWorld, true).map((a) => a.action)).toEqual(["sleep", "stop", "restart", "force-stop"]);
    expect(powerActions(newClassic, true).map((a) => a.action)).toEqual(["sleep", "stop", "force-stop"]);
    expect(powerActions(oldWorld, true).map((a) => a.action)).toEqual(["sleep", "stop", "force-stop"]);
  });

  it("toggles Sleep and Wake based on sleeping state without marking it destructive", () => {
    const awakeAction = powerActions(newWorld, true, false).find((a) => a.action === "sleep");
    expect(awakeAction).toEqual({ action: "sleep", label: "Sleep", danger: false });
    const sleepingAction = powerActions(newWorld, true, true).find((a) => a.action === "wake");
    expect(sleepingAction).toEqual({ action: "wake", label: "Wake", danger: false });
    expect(powerActions(newWorld, true, true).map((a) => a.action)).toEqual([
      "wake",
      "stop",
      "restart",
      "force-stop",
    ]);
  });

  it("offers only Start when the Mac is stopped", () => {
    for (const vm of [newWorld, newClassic, oldWorld]) {
      expect(powerActions(vm, false).map((a) => a.action)).toEqual(["launch"]);
    }
  });
});
