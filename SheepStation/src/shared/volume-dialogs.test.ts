import { describe, expect, it } from "vitest";
import {
  forgetVolumePlan,
  handOverPlan,
  writablePersistencePlan,
  type ForgetVolumeChoice,
  type WritablePersistenceChoice,
} from "./volume-dialogs.ts";

describe("handOverPlan: cancel versus confirm", () => {
  it("hands the disk over when confirmed", () => {
    expect(handOverPlan(true)).toEqual({ action: "hand-over" });
  });

  it("says something when dismissed, rather than doing nothing", () => {
    // The confirm() this replaces always returned false, so the button was a silent no-op. A
    // cancel that produced no message would be indistinguishable from that same bug returning.
    const plan = handOverPlan(false);
    expect(plan.action).toBe("tell");
    if (plan.action !== "tell") return;
    expect(plan.message.length).toBeGreaterThan(0);
  });

  it("gives a dismissal no work to do, so no storage overlay can be raised", () => {
    expect(handOverPlan(false).action).not.toBe("hand-over");
  });
});

describe("forgetVolumePlan: three outcomes, not two", () => {
  it("can mean 'do not do this at all'", () => {
    // The bug being fixed: the old confirm() spent its cancel on "do not delete", so backing out
    // was not expressible and the disk was disconnected whatever the user clicked.
    const plan = forgetVolumePlan("cancel");
    expect(plan.action).toBe("tell");
    if (plan.action !== "tell") return;
    expect(plan.message.length).toBeGreaterThan(0);
  });

  it("disconnects without deleting when the file is kept", () => {
    const plan = forgetVolumePlan("keep");
    expect(plan.action).toBe("forget");
    if (plan.action !== "forget") return;
    expect(plan.deleteImage).toBe(false);
    expect(plan.success).toContain("still on this computer");
  });

  it("deletes only when deletion was chosen explicitly", () => {
    const plan = forgetVolumePlan("delete");
    expect(plan.action).toBe("forget");
    if (plan.action !== "forget") return;
    expect(plan.deleteImage).toBe(true);
  });

  it("never deletes on any path other than the explicit one", () => {
    // The destructive flag must be reachable from exactly one choice. A default that carried it
    // would be a permanent data loss triggered by Enter.
    const destructive = (["cancel", "keep", "delete"] as ForgetVolumeChoice[])
      .filter((choice) => {
        const plan = forgetVolumePlan(choice);
        return plan.action === "forget" && plan.deleteImage;
      });
    expect(destructive).toEqual(["delete"]);
  });

  it("gives the three choices three distinct outcomes", () => {
    const plans = (["cancel", "keep", "delete"] as ForgetVolumeChoice[]).map(forgetVolumePlan);
    expect(new Set(plans.map((plan) => JSON.stringify(plan))).size).toBe(3);
  });

  it("only the acting choices carry a success message to announce", () => {
    // A cancel has no VolumeActionResult to announce, so it must not pretend to one.
    expect(forgetVolumePlan("cancel")).not.toHaveProperty("success");
  });
});

describe("writablePersistencePlan: session vs remember vs cancel", () => {
  it("maps each choice to its distinct persistence plan", () => {
    expect(writablePersistencePlan("cancel")).toEqual({
      action: "tell",
      message: "The disk was not attached.",
    });
    expect(writablePersistencePlan("session")).toEqual({
      action: "attach",
      sessionOnly: true,
    });
    expect(writablePersistencePlan("remember")).toEqual({
      action: "attach",
      sessionOnly: false,
    });
    const plans = (["cancel", "session", "remember"] as WritablePersistenceChoice[])
      .map(writablePersistencePlan);
    expect(new Set(plans.map((p) => JSON.stringify(p))).size).toBe(3);
  });
});
