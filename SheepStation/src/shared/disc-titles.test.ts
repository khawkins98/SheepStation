/**
 * Covers the fix for the "disc shows a 64-hex cache filename" defect: the app must display the
 * title the user actually picked, not the content-addressed cache path `stage_software` returns.
 */
import { describe, expect, it } from "vitest";
import {
  discTitleFor,
  MAX_VOLUME_NAME_LENGTH,
  rememberDiscTitle,
  titleFromFileName,
  volumeNameFor,
  type DiscTitleRecord,
} from "./disc-titles.ts";

describe("rememberDiscTitle", () => {
  it("adds a new path/title pair without mutating the input", () => {
    const before: DiscTitleRecord = { "/cache/a.img": "Existing Title" };
    const after = rememberDiscTitle(before, "/cache/b.img", "Glider PRO");
    expect(after).toEqual({ "/cache/a.img": "Existing Title", "/cache/b.img": "Glider PRO" });
    expect(before).toEqual({ "/cache/a.img": "Existing Title" });
  });

  it("overwrites an existing title for the same path", () => {
    const before: DiscTitleRecord = { "/cache/a.img": "Old Title" };
    expect(rememberDiscTitle(before, "/cache/a.img", "New Title")).toEqual({
      "/cache/a.img": "New Title",
    });
  });

  it("ignores an empty path or title, returning the input untouched", () => {
    const before: DiscTitleRecord = { "/cache/a.img": "Existing Title" };
    expect(rememberDiscTitle(before, "", "Something")).toBe(before);
    expect(rememberDiscTitle(before, "/cache/b.img", "")).toBe(before);
  });
});

describe("discTitleFor", () => {
  it("returns the remembered title for a known path", () => {
    const titles: DiscTitleRecord = { "/cache/4f1c9e.img": "Glider PRO" };
    expect(discTitleFor(titles, "/cache/4f1c9e.img", "4f1c9e.img")).toBe("Glider PRO");
  });

  it("falls back when nothing was ever remembered for the path", () => {
    // e.g. a disc staged before this record existed, or by an older version of the app --
    // the fallback (the caller's best human-readable guess) is used, never a raw lookup miss.
    expect(discTitleFor({}, "/cache/unknown.img", "unknown.img")).toBe("unknown.img");
  });
});

describe("volumeNameFor", () => {
  it("passes a short, plain title through unchanged", () => {
    expect(volumeNameFor("Glider PRO")).toBe("Glider PRO");
  });

  it("truncates to the 27-character HFS volume name limit", () => {
    const title = "This Title Is Way Too Long For HFS"; // 35 chars
    const name = volumeNameFor(title);
    expect(name).toHaveLength(MAX_VOLUME_NAME_LENGTH);
    expect(name).toBe(title.slice(0, MAX_VOLUME_NAME_LENGTH));
  });

  it("replaces colons, which classic Mac OS reserves as its path separator", () => {
    expect(volumeNameFor("Marathon: Durandal")).toBe("Marathon- Durandal");
  });

  it("is idempotent, so the same title always resolves to the same volume name", () => {
    const title = "SimCity 2000: Special Edition CD";
    expect(volumeNameFor(volumeNameFor(title))).toBe(volumeNameFor(title));
  });
});

describe("titleFromFileName", () => {
  it("strips a single extension", () => {
    expect(titleFromFileName("gliderpro9.sit")).toBe("gliderpro9");
  });

  it("strips only the last extension from a multi-dot name", () => {
    expect(titleFromFileName("glider.pro.9.sit")).toBe("glider.pro.9");
  });

  it("leaves a name with no extension unchanged", () => {
    expect(titleFromFileName("GliderPRO")).toBe("GliderPRO");
  });

  it("leaves a dotfile-style name unchanged rather than emptying it", () => {
    // A leading dot is not an extension separator here (matches lastIndexOf(".") > 0).
    expect(titleFromFileName(".hidden")).toBe(".hidden");
  });
});
