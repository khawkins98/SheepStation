import { afterEach, describe, expect, it, vi } from "vitest";
import { copyTextFrom, summaryToast } from "./copy-text.ts";

const SUMMARY = "SheepStation version: 1.0.0\nOS: macos\nMac OS target: macos922\nMac memory: 256 MB\n";

function stubClipboard(write: (items: { data: Record<string, Promise<Blob>> }[]) => Promise<void>) {
  vi.stubGlobal("navigator", { clipboard: { write } });
  vi.stubGlobal("ClipboardItem", class { constructor(readonly data: Record<string, Promise<Blob>>) {} });
}

afterEach(() => vi.unstubAllGlobals());

describe("copyTextFrom", () => {
  it("puts exactly the fetched text on the clipboard, as plain text only", async () => {
    const copied: string[] = [];
    stubClipboard(async ([item]) => {
      expect(Object.keys(item.data)).toEqual(["text/plain"]);
      copied.push(await (await item.data["text/plain"]).text());
    });
    expect(await copyTextFrom(Promise.resolve(SUMMARY))).toBe(true);
    expect(copied).toEqual([SUMMARY]);
  });

  it("starts the write during the click, before the text has arrived", () => {
    const write = vi.fn(() => new Promise<void>(() => {}));
    stubClipboard(write);
    void copyTextFrom(new Promise<string>(() => {}));
    expect(write).toHaveBeenCalledTimes(1);
  });

  it("reports failure when the clipboard refuses", async () => {
    stubClipboard(async () => { throw new Error("NotAllowedError"); });
    expect(await copyTextFrom(Promise.resolve(SUMMARY))).toBe(false);
  });

  it("reports failure when the summary cannot be read", async () => {
    stubClipboard(async ([item]) => { await item.data["text/plain"]; });
    expect(await copyTextFrom(Promise.reject(new Error("no such Mac")))).toBe(false);
  });

  it("reports failure when there is no clipboard", async () => {
    vi.stubGlobal("navigator", {});
    expect(await copyTextFrom(Promise.resolve(SUMMARY))).toBe(false);
  });
});

it("never says copied after a refusal", async () => {
  vi.stubGlobal("navigator", {});
  const [message, kind] = summaryToast(await copyTextFrom(Promise.resolve(SUMMARY)));
  expect(kind).toBe("error");
  expect(message).toContain("could not be copied");
  expect(summaryToast(true)[1]).toBe("success");
});
