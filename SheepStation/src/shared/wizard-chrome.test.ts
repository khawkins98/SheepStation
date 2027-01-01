import { describe, expect, it } from "vitest";
import { renderWizardNav, renderWizardProgress, setupStepOrder, setupStepMove, setupCanRevisit } from "./wizard-chrome.ts";

const NEWWORLD = [
  { label: "Mac OS", index: 0 },
  { label: "Boot Media", index: 2 },
  { label: "Review", index: 3 },
];

describe("wizard step indicator", () => {
  it("offers only completed steps as buttons, marks the current one, and leaves future steps inert", () => {
    const html = renderWizardProgress(NEWWORLD, 2, false);
    expect([...html.matchAll(/data-action="wizard-goto" data-step="(\d+)"/g)].map((m) => m[1])).toEqual(["0"]);
    expect([...html.matchAll(/aria-current="step"/g)]).toHaveLength(1);
    expect(html).toMatch(/<li class="wizard-step-indicator active" aria-current="step">\s*<span class="step-num" aria-hidden="true">2<\/span>\s*<span class="step-label">Boot Media<\/span>/);
    // The future step is text, not a control: nothing to tab to, nothing to click.
    const review = html.slice(html.indexOf("upcoming"));
    expect(review).not.toContain("<button");
    expect(review).toContain("Review");
  });

  it("numbers visible steps 1..n even when the Mac OS 9.2.2 path skips the ROM index", () => {
    const html = renderWizardProgress(NEWWORLD, 3, false);
    expect(html).toContain(", step 3 of 3");
    expect([...html.matchAll(/data-step="(\d+)"/g)].map((m) => m[1])).toEqual(["0", "2"]);
  });

  it("disables the way back while a Mac is being created", () => {
    const html = renderWizardProgress(NEWWORLD, 3, true);
    expect([...html.matchAll(/data-action="wizard-goto"[^>]*disabled/g)]).toHaveLength(2);
  });
});

describe("wizard button bar", () => {
  const next = '<button class="btn btn-primary" data-action="wizard-next">Next</button>';

  it("puts Cancel alone at the leading edge and Back beside the primary at the trailing edge", () => {
    const html = renderWizardNav({ back: true, primary: next });
    const order = [...html.matchAll(/data-action="([\w-]+)"/g)].map((m) => m[1]);
    expect(order).toEqual(["wizard-cancel", "wizard-back", "wizard-next"]);
    const forward = html.slice(html.indexOf("wizard-nav__forward"));
    expect(forward).not.toContain("wizard-cancel");
    expect(forward).toContain("wizard-back");
  });

  it("omits Back on the first step instead of disabling it", () => {
    const html = renderWizardNav({ back: false, primary: next });
    expect(html).not.toContain("wizard-back");
  });

  it("disables Cancel and Back while busy", () => {
    const html = renderWizardNav({ back: true, busy: true, primary: next });
    expect(html).toContain('data-action="wizard-cancel" disabled');
    expect(html).toContain('data-action="wizard-back" disabled');
  });
});

describe("Connectix-style setup sequence", () => {
  it("requires naming before the conclusion even though conclusion keeps its legacy id", () => {
    expect(setupStepOrder(false)).toEqual([0, 6, 2, 4, 3]);
    expect(setupStepMove(false, 2, 1)).toBe(4);
    expect(setupStepMove(false, 4, 1)).toBe(3);
    expect(setupStepMove(false, 3, -1)).toBe(4);
    expect(setupCanRevisit(false, 4, 3)).toBe(false);
    expect(setupCanRevisit(false, 3, 4)).toBe(true);
  });
  it("preserves the Old World ROM requirement and refuses absent or out-of-range steps", () => {
    expect(setupStepOrder(true)).toEqual([0, 6, 1, 2, 4, 3]);
    expect(setupStepMove(true, 0, 1)).toBe(6);
    expect(setupStepMove(true, 6, 1)).toBe(1);
    expect(setupStepMove(false, 2, -1)).toBe(6);
    expect(setupCanRevisit(false, 2, 6)).toBe(true);
    expect(setupCanRevisit(false, 6, 2)).toBe(false);
    expect(setupStepMove(false, 0, -1)).toBeNull();
    expect(setupStepMove(false, 3, 1)).toBeNull();
    expect(setupStepMove(false, 1, 1)).toBeNull();
    for (const target of [-1, 1, 99, Number.NaN]) expect(setupCanRevisit(false, 3, target)).toBe(false);
  });
});
