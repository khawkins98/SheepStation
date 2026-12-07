import { describe, expect, it } from "vitest";
import { releaseChord } from "./release-chord.ts";

/**
 * The release chord had three spellings: a hardcoded Cmd-Shift-F5 menu accelerator, a
 * hardcoded "Ctrl-F5" tooltip, and a value derived from the `hotkey` pref. The emulator
 * honours the pref, so the other two were telling users about a chord nothing listened for.
 * See the IA spec, section 3.9.1.
 */
describe("release chord", () => {
  it("defaults to Ctrl+F5, matching the emulator's default hotkey bitmask", () => {
    expect(releaseChord(undefined)).toBe("Ctrl+F5");
    expect(releaseChord("")).toBe("Ctrl+F5");
    expect(releaseChord("1")).toBe("Ctrl+F5");
  });

  it("reads each modifier bit", () => {
    expect(releaseChord("2")).toBe("Opt+F5");
    expect(releaseChord("4")).toBe("Cmd+F5");
  });

  it("combines bits in a stable order", () => {
    expect(releaseChord("3")).toBe("Ctrl+Opt+F5");
    expect(releaseChord("5")).toBe("Ctrl+Cmd+F5");
    expect(releaseChord("6")).toBe("Opt+Cmd+F5");
    expect(releaseChord("7")).toBe("Ctrl+Opt+Cmd+F5");
  });

  it("never claims a bare F5 releases the guest", () => {
    // A zero or unrecognised bitmask must not degrade into a single key the emulator
    // is not listening for.
    expect(releaseChord("0")).toBe("Ctrl+F5");
    expect(releaseChord("nonsense")).toBe("Ctrl+F5");
    expect(releaseChord("8")).toBe("Ctrl+F5");
  });
});
