import { describe, expect, it } from "vitest";
import { catalogResolutionOutcome } from "./catalog-outcome.ts";

describe("catalogResolutionOutcome", () => {
  it("maps a fetched resolution to an insert outcome carrying its path and cache state", () => {
    expect(
      catalogResolutionOutcome({ kind: "fetched", path: "/tmp/staged/nanosaur.dsk", cached: false }),
    ).toEqual({ kind: "insert", path: "/tmp/staged/nanosaur.dsk", cached: false });
  });

  it("carries a cache hit through so the caller can say so instead of claiming a download", () => {
    expect(
      catalogResolutionOutcome({ kind: "fetched", path: "/tmp/staged/nanosaur.dsk", cached: true }),
    ).toEqual({ kind: "insert", path: "/tmp/staged/nanosaur.dsk", cached: true });
  });

  it("maps a linkout resolution to an instruction, never an excuse", () => {
    const outcome = catalogResolutionOutcome({
      kind: "linkout",
      url: "https://macintoshgarden.org/games/example",
      reason: "Macintosh Garden has no public download API.",
    });
    expect(outcome.kind).toBe("linkout");
    if (outcome.kind !== "linkout") throw new Error("unreachable");
    expect(outcome.url).toBe("https://macintoshgarden.org/games/example");
    // The message tells the user what to do next -- it leads with the instruction, not the
    // backend's maintainer-facing justification for why this source works differently.
    expect(outcome.message.toLowerCase()).not.toContain("error");
    expect(outcome.message.toLowerCase()).not.toContain("fail");
    expect(outcome.message).toContain("drag the downloaded file onto this window");
    // The backend's reason survives verbatim, but only as an optional detail the UI can put
    // behind a "Why?" disclosure -- not as the headline.
    expect(outcome.reasonDetail).toBe("Macintosh Garden has no public download API.");
  });
});
