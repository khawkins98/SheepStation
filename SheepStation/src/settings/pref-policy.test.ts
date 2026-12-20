/**
 * Behavioural tests for how an absent preference is read.
 *
 * These exist because the previous guard asserted on source *text*, so it could not tell "the code
 * moved" from "the behaviour broke" -- and it failed in the shape of the harmless one. See the
 * module header for the regression that slipped through (#855).
 *
 * The assertions to keep are the asymmetries: hardcursor infers from the Mac generation and
 * dynamic_resize does not, and Follow Window Size does not consult the mode list. A test that only
 * checked each key's happy path would have passed against the bug.
 */
import { describe, expect, it } from "vitest";
import {
  consoleShouldFollowGuestSize,
  consoleFitsWindowToFramebuffer,
  consoleShouldFitOnFramebufferSize,
  followWindowSizeOn,
  graphicsAdapterDisplayPolicy,
  hardwareCursorOn,
  videoModeListIsFull,
  videoModeListPolicy,
} from "./pref-policy.ts";

describe("followWindowSizeOn", () => {
  it("is off when the key is absent", () => {
    // The regression: every Mac predating the feature is missing this key, and for all of them the
    // emulator drops the resize request. Absent must not read as On.
    expect(followWindowSizeOn("")).toBe(false);
  });

  it("is on only for an explicit true", () => {
    expect(followWindowSizeOn("true")).toBe(true);
    expect(followWindowSizeOn("false")).toBe(false);
  });

  it("takes no input but dynamic_resize", () => {
    // #855 in its most direct form: the mode list must not be able to reach this answer. A single
    // parameter makes that structural, and this asserts the signature has not grown one back.
    expect(followWindowSizeOn.length).toBe(1);
  });
});

describe("hardwareCursorOn", () => {
  it("infers absent from the Mac generation, unlike dynamic_resize", () => {
    // Safe here precisely because normalize_newworld_prefs seeds the key. This asymmetry is the
    // reason a single shared "absent means default" helper would be wrong.
    expect(hardwareCursorOn("", true)).toBe(true);
    expect(hardwareCursorOn("", false)).toBe(false);
  });

  it("lets a stored value override the generation default in both directions", () => {
    expect(hardwareCursorOn("false", true)).toBe(false);
    expect(hardwareCursorOn("true", false)).toBe(true);
  });
});

describe("videoModeListIsFull", () => {
  it("reads absent as the legacy list", () => {
    expect(videoModeListIsFull("")).toBe(false);
    expect(videoModeListIsFull("legacy")).toBe(false);
    expect(videoModeListIsFull("full")).toBe(true);
  });
});

describe("videoModeListPolicy", () => {
  it("reads absent as the legacy list", () => {
    expect(videoModeListPolicy("")).toBe("legacy");
    expect(videoModeListPolicy("legacy")).toBe("legacy");
    expect(videoModeListPolicy("full")).toBe("full");
    expect(videoModeListPolicy("authentic")).toBe("authentic");
  });
});

describe("graphicsAdapterDisplayPolicy", () => {
  it.each(["default", "sheepstation"] as const)(
    "gives %s all host-managed mode controls",
    (adapter) => {
      // Positive control: the ATI restrictions below must not disable native framebuffer paths.
      expect(graphicsAdapterDisplayPolicy(adapter)).toEqual({
        managesStartupResolution: true,
        managesAvailableResolutions: true,
        followsHostWindow: true,
      });
    },
  );

  it.each(["rage128", "r100"] as const)(
    "keeps generated-driver mode controls away from %s",
    (adapter) => {
      expect(graphicsAdapterDisplayPolicy(adapter)).toEqual({
        managesStartupResolution: false,
        managesAvailableResolutions: false,
        followsHostWindow: adapter === "rage128",
      });
    },
  );
});

describe("consoleShouldFollowGuestSize", () => {
  const following = {
    prefsLoadedForThisVm: true,
    atiGraphics: false,
    storedDynamicResize: "true",
  };

  it("follows when the preference is on and nothing blocks it", () => {
    // The positive control. Without it, every assertion below passes on a function that is
    // hardwired to false.
    expect(consoleShouldFollowGuestSize(following)).toBe(true);
    expect(consoleShouldFollowGuestSize({ ...following, adapter: "sheepstation" })).toBe(true);
  });

  it("fails safe while another VM's prefs are loaded", () => {
    // Otherwise a stale view can resize a guest the user is not looking at.
    expect(consoleShouldFollowGuestSize({ ...following, prefsLoadedForThisVm: false })).toBe(false);
  });

  it("follows Rage128 and SheepStation Display but excludes R100", () => {
    expect(consoleShouldFollowGuestSize({ ...following, atiGraphics: true, adapter: "rage128" })).toBe(true);
    expect(consoleShouldFollowGuestSize({ ...following, atiGraphics: false, adapter: "sheepstation" })).toBe(true);
    expect(consoleShouldFollowGuestSize({ ...following, atiGraphics: true, r100Graphics: true })).toBe(false);
    expect(consoleShouldFollowGuestSize({ ...following, atiGraphics: false, adapter: "r100" })).toBe(false);
  });

  it("does not follow for a Mac missing the key, even with both gates clear", () => {
    expect(consoleShouldFollowGuestSize({ ...following, storedDynamicResize: "" })).toBe(false);
    expect(consoleShouldFollowGuestSize({ ...following, adapter: "sheepstation", storedDynamicResize: "" })).toBe(false);
  });
});

describe("consoleFitsWindowToFramebuffer (#2660)", () => {
  const base = { prefsLoadedForThisVm: true, atiGraphics: false, storedDynamicResize: "true" };

  it("fits for native ATI even though ATI never asks the guest for a mode", () => {
    const ati = { ...base, atiGraphics: true, storedDynamicResize: "" };
    expect(consoleShouldFollowGuestSize(ati)).toBe(false);
    expect(consoleFitsWindowToFramebuffer(ati)).toBe(true);
  });

  it("matches follow mode for Standard Display and SheepStation Display", () => {
    expect(consoleFitsWindowToFramebuffer(base)).toBe(true);
    expect(consoleFitsWindowToFramebuffer({ ...base, adapter: "sheepstation" })).toBe(true);
    expect(consoleFitsWindowToFramebuffer({ ...base, storedDynamicResize: "" })).toBe(false);
    expect(consoleFitsWindowToFramebuffer({ ...base, adapter: "sheepstation", storedDynamicResize: "" })).toBe(false);
    expect(consoleFitsWindowToFramebuffer({ ...base, prefsLoadedForThisVm: false })).toBe(false);
  });
});

describe("consoleShouldFitOnFramebufferSize (#2660)", () => {
  it("follow mode fits on every observation, including the first", () => {
    expect(consoleShouldFitOnFramebufferSize({ followsGuestSize: true, previousSize: undefined, size: "640x480" })).toBe(true);
  });

  it("ATI fitting waits for a guest-made size change", () => {
    expect(consoleShouldFitOnFramebufferSize({ followsGuestSize: false, previousSize: undefined, size: "800x600" })).toBe(false);
    expect(consoleShouldFitOnFramebufferSize({ followsGuestSize: false, previousSize: "800x600", size: "800x600" })).toBe(false);
    expect(consoleShouldFitOnFramebufferSize({ followsGuestSize: false, previousSize: "800x600", size: "640x480" })).toBe(true);
  });
});
