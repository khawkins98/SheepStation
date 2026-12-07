import { describe, expect, it } from "vitest";
import {
  changedNamePath,
  renameOfferLines,
  renameOfferPlan,
  renameOfferSummary,
  renameReport,
  stagedRenameReport,
  type NameChange,
} from "./hfs-names.ts";

const change = (from: string, to: string, folder = ""): NameChange => ({ folder, from, to });

describe("what the rename offer shows", () => {
  it("names the file the way the user will look for it", () => {
    expect(changedNamePath(change("a.jpg", "b.jpg"))).toBe("a.jpg");
    expect(changedNamePath(change("a.jpg", "b.jpg", "Photos/2026"))).toBe("Photos/2026/a.jpg");
  });

  it("shows old and new for each change", () => {
    const lines = renameOfferLines([change("screen_shot_ 2026-06-10 at 14.08.06.jpg", "screen_shot_ 2026-06-10 at.jpg")]);
    expect(lines).toEqual(["screen_shot_ 2026-06-10 at 14.08.06.jpg → screen_shot_ 2026-06-10 at.jpg"]);
  });

  it("caps the list so the buttons stay on screen, and counts the rest", () => {
    const many = Array.from({ length: 12 }, (_, i) => change(`long-${i}`, `short-${i}`));
    const lines = renameOfferLines(many, 8);
    expect(lines).toHaveLength(9);
    expect(lines[7]).toBe("long-7 → short-7");
    expect(lines[8]).toBe("and 4 more");
  });

  it("does not say 'and 0 more' when everything fits", () => {
    const lines = renameOfferLines([change("a", "b"), change("c", "d")], 8);
    expect(lines).toEqual(["a → b", "c → d"]);
  });

  it("counts in the plural the situation really has", () => {
    expect(renameOfferSummary([change("a", "b")])).toContain("One name");
    expect(renameOfferSummary([change("a", "b"), change("c", "d")])).toContain("2 names");
  });
});

describe("what the app says afterwards", () => {
  it("gives the new name of a single file, so it can be found", () => {
    expect(renameReport([change("a very long screenshot.jpg", "a very long screensh.jpg")]))
      .toBe("Renamed to fit the Mac: “a very long screenshot.jpg” is now “a very long screensh.jpg”.");
  });

  it("lists a few new names and counts the rest", () => {
    const many = Array.from({ length: 5 }, (_, i) => change(`from-${i}`, `to-${i}`));
    expect(renameReport(many)).toBe("5 items were renamed to fit the Mac, including “to-0”, “to-1”, “to-2”.");
  });

  it("says nothing when nothing was renamed", () => {
    expect(renameReport([])).toBe("");
  });
});

describe("what the Library says after it shortens", () => {
  // The Library does not ask -- see stagedRenameReport's own doc comment for why -- so this
  // report is the ONLY place the user learns a file is under a different name.
  it("gives the new name and warns that renaming can affect the software", () => {
    const report = stagedRenameReport([
      change("ReadMeFirstBeforeYouInstall.txt", "ReadMeFirstBeforeYouInsta.txt"),
    ]);
    expect(report).toContain("is now “ReadMeFirstBeforeYouInsta.txt”");
    expect(report).toContain("looks for its files by name");
  });

  // The caveat is the load-bearing half: without it, a title that launches and then fails is
  // mysterious rather than attributable. It must survive the many-files wording too.
  it("keeps the warning when many files were renamed", () => {
    const many = Array.from({ length: 6 }, (_, i) => change(`from-${i}`, `to-${i}`));
    expect(stagedRenameReport(many)).toContain("6 items were renamed");
    expect(stagedRenameReport(many)).toContain("can change how the software runs");
  });

  it("says nothing at all when nothing was shortened", () => {
    expect(stagedRenameReport([])).toBe("");
  });
});

describe("the offer's two endings", () => {
  it("renames and reports on confirm", () => {
    const plan = renameOfferPlan(true, [change("a", "b")], "nothing happened");
    expect(plan).toEqual({ action: "rename", report: renameReport([change("a", "b")]) });
  });

  // A cancel that closed on silence would read exactly like an action that quietly failed,
  // which is the failure this app's whole dialog seam exists to remove (design spec 4.4).
  it("says what did not happen on cancel", () => {
    const plan = renameOfferPlan(false, [change("a", "b")], "The disk is still open on this computer.");
    expect(plan).toEqual({ action: "tell", message: "The disk is still open on this computer." });
  });
});
