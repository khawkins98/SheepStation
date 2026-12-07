import { describe, expect, it } from "vitest";
import { attemptModalClose, isModalCloseBlocked } from "./modal-busy-guard.ts";

describe("isModalCloseBlocked", () => {
  it("allows a user-initiated close when nothing is busy", () => {
    expect(isModalCloseBlocked("user", null)).toBe(false);
  });

  it("blocks a user-initiated close while a storage-busy operation is in flight", () => {
    expect(isModalCloseBlocked("user", { vmId: "vm-1", label: 'Downloading "Nanosaur"…' })).toBe(true);
  });

  it("blocks a user-initiated close regardless of which vm the busy operation targets", () => {
    // The busy overlay covers the whole app, not just the console for its vmId, so a modal for
    // any vm must be blocked from closing while ANY operation is in flight -- there is no
    // "this busy operation doesn't concern this modal" case.
    expect(isModalCloseBlocked("user", { vmId: "some-other-vm", label: "Preparing disc…" })).toBe(true);
  });

  it("never blocks a programmatic close, even while busy", () => {
    // The busy operation itself closing the modal it owns (e.g. resolveCatalogEntry dismissing
    // the picker once it knows what to stage) must always proceed -- it runs from inside the
    // very withStorageBusy scope that set `busy`, and blocking it identically to a user close
    // leaves the modal stuck open (see attemptModalClose's regression tests below).
    expect(isModalCloseBlocked("programmatic", { vmId: "vm-1", label: "Preparing disc…" })).toBe(false);
  });
});

describe("attemptModalClose", () => {
  it("dismisses and reports success when nothing is busy", () => {
    let dismissed = false;
    const closed = attemptModalClose("user", null, () => { dismissed = true; });
    expect(closed).toBe(true);
    expect(dismissed).toBe(true);
  });

  // Regression pin for the 2026-08 bug: a first fix gated close() on busy state alone, which
  // correctly stopped a user pressing Escape/Tab+Enter mid-fetch, but ALSO silently swallowed
  // resolveCatalogEntry's own closeModal() call on the success path -- that call runs from
  // inside its own still-open withStorageBusy scope. The result: the modal never actually
  // closed, reappeared stale once the overlay cleared, and every later "show-catalog" action
  // no-op'd because showCatalogModal early-returns while #catalog-modal still exists. These two
  // cases together pin the fix: same busy state, opposite outcome, driven only by origin.

  it("does NOT dismiss a user-initiated close while busy -- the guard this module exists for", () => {
    let dismissed = false;
    const closed = attemptModalClose(
      "user",
      { vmId: "vm-1", label: 'Fetching "Nanosaur"…' },
      () => { dismissed = true; },
    );
    expect(closed).toBe(false);
    expect(dismissed).toBe(false);
  });

  it("DOES dismiss a programmatic close while busy -- the regression this module was fixed to prevent", () => {
    let dismissed = false;
    const closed = attemptModalClose(
      "programmatic",
      { vmId: "vm-1", label: 'Preparing "Nanosaur"…' },
      () => { dismissed = true; },
    );
    expect(closed).toBe(true);
    expect(dismissed).toBe(true);
  });
});
