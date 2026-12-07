import { describe, expect, it } from "vitest";
import {
  WORK_DISK_NAME_MAX,
  validateWorkDiskForm,
  workDiskLimits,
  workDiskPlan,
} from "./work-disk-form.ts";

const LIMITS = { minMb: 32, maxMb: 8000, defaultMb: 250 };

describe("workDiskLimits", () => {
  it("uses the backend's own range when the emulator has answered", () => {
    expect(workDiskLimits({ workDiskMinMb: 64, workDiskMaxMb: 512, workDiskDefaultMb: 128 }))
      .toEqual({ minMb: 64, maxMb: 512, defaultMb: 128 });
  });

  it("falls back to the backend's defaults when nothing has been measured yet", () => {
    // null is "not asked yet", not "no limits": offering an unbounded size here would let the
    // dialog accept something create_work_disk then refuses.
    expect(workDiskLimits(null)).toEqual(LIMITS);
    expect(workDiskLimits(undefined)).toEqual(LIMITS);
  });

  it("fills in only the fields the backend left out", () => {
    expect(workDiskLimits({ workDiskMaxMb: 400 })).toEqual({ minMb: 32, maxMb: 400, defaultMb: 250 });
  });
});

describe("validateWorkDiskForm name boundaries", () => {
  it("accepts a name of exactly the HFS maximum", () => {
    const name = "x".repeat(WORK_DISK_NAME_MAX);
    const result = validateWorkDiskForm(name, "250", LIMITS);
    expect(result).toEqual({ ok: true, request: { name, sizeMb: 250 } });
  });

  it("rejects one character past the HFS maximum, and says what the limit is", () => {
    const result = validateWorkDiskForm("x".repeat(WORK_DISK_NAME_MAX + 1), "250", LIMITS);
    expect(result.ok).toBe(false);
    if (result.ok) return;
    expect(result.field).toBe("name");
    expect(result.message).toContain(String(WORK_DISK_NAME_MAX));
    expect(result.message).toContain(String(WORK_DISK_NAME_MAX + 1));
  });

  it("rejects an empty or whitespace-only name", () => {
    for (const raw of ["", "   ", "\t"]) {
      const result = validateWorkDiskForm(raw, "250", LIMITS);
      expect(result.ok).toBe(false);
      if (!result.ok) expect(result.field).toBe("name");
    }
  });

  it("trims the name, and measures the length after trimming", () => {
    // 27 characters plus surrounding spaces is a legal name, not an over-long one.
    const padded = `  ${"x".repeat(WORK_DISK_NAME_MAX)}  `;
    expect(validateWorkDiskForm(padded, "250", LIMITS))
      .toEqual({ ok: true, request: { name: "x".repeat(WORK_DISK_NAME_MAX), sizeMb: 250 } });
  });

  it("reports the name before the size when both are wrong", () => {
    // Focus lands in the name field; reporting the size first would move the goalposts.
    const result = validateWorkDiskForm("", "not a number", LIMITS);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.field).toBe("name");
  });
});

describe("validateWorkDiskForm size boundaries", () => {
  it("accepts both ends of the backend's range", () => {
    expect(validateWorkDiskForm("Work Disk", "32", LIMITS))
      .toEqual({ ok: true, request: { name: "Work Disk", sizeMb: 32 } });
    expect(validateWorkDiskForm("Work Disk", "8000", LIMITS))
      .toEqual({ ok: true, request: { name: "Work Disk", sizeMb: 8000 } });
  });

  it("rejects one megabyte outside either end, quoting the real limits", () => {
    for (const raw of ["31", "8001"]) {
      const result = validateWorkDiskForm("Work Disk", raw, LIMITS);
      expect(result.ok).toBe(false);
      if (result.ok) return;
      expect(result.field).toBe("size");
      expect(result.message).toContain("32");
      // Thousands separator, as the user reads it -- and NOT "8000", so a regression back
      // to a raw number fails here rather than only being noticed in a screenshot.
      expect(result.message).toContain("8,000");
      expect(result.message).not.toContain("8000");
    }
  });

  it("honours a narrowed range from the backend rather than the fallback one", () => {
    const narrow = { minMb: 100, maxMb: 200, defaultMb: 150 };
    expect(validateWorkDiskForm("Work Disk", "250", narrow).ok).toBe(false);
    expect(validateWorkDiskForm("Work Disk", "100", narrow).ok).toBe(true);
  });

  it("refuses a size it would otherwise silently reinterpret", () => {
    // parseInt reads "250abc" as 250 and "2.5" as 2. Acting on a number the user did not type
    // is worse than asking again.
    for (const raw of ["250abc", "2.5", "250.0", "1e3", " ", "", "-40", "+250"]) {
      const result = validateWorkDiskForm("Work Disk", raw, LIMITS);
      expect(result.ok, `expected ${JSON.stringify(raw)} to be refused`).toBe(false);
      if (!result.ok) expect(result.field).toBe("size");
    }
  });

  it("names the default size in the not-a-number message, so there is an example to copy", () => {
    const result = validateWorkDiskForm("Work Disk", "big", LIMITS);
    expect(result.ok).toBe(false);
    if (!result.ok) expect(result.message).toContain("250");
  });
});

describe("workDiskPlan: cancel versus confirm", () => {
  it("turns a confirmed dialog into a create carrying what was asked for", () => {
    const plan = workDiskPlan({ name: "Scratch", sizeMb: 512 });
    expect(plan.action).toBe("create");
    if (plan.action !== "create") return;
    expect(plan.request).toEqual({ name: "Scratch", sizeMb: 512 });
    expect(plan.busyLabel).toContain("Scratch");
  });

  it("turns a dismissal into something the app says, never into nothing", () => {
    // The whole bug being fixed here was a button that produced no dialog and no message. A
    // cancel that produced no message either would leave the two indistinguishable.
    const plan = workDiskPlan(null);
    expect(plan.action).toBe("tell");
    if (plan.action !== "tell") return;
    expect(plan.message.length).toBeGreaterThan(0);
  });

  it("gives a cancel no busy scope, so no storage overlay can be left up", () => {
    // withStorageBusy is entered only on the "create" branch, and only that branch carries a
    // label to enter it with. A cancel therefore cannot raise the overlay -- and so cannot
    // strand it either.
    const plan = workDiskPlan(null);
    expect(plan.action).not.toBe("create");
    expect(plan).not.toHaveProperty("busyLabel");
  });

  it("distinguishes the two outcomes by their action, not by a falsy value", () => {
    const cancelled = workDiskPlan(null);
    const confirmed = workDiskPlan({ name: "Work Disk", sizeMb: 250 });
    expect(cancelled.action).not.toBe(confirmed.action);
  });
});
