import { describe, expect, it } from "vitest";
import {
  type FreshDeps,
  type FreshElement,
  freshAttr,
  freshClick,
  freshEnabled,
  freshSelected,
  freshText,
  isPreDispatchClickError,
  isStaleOrAbsent,
  waitForFreshDisabled,
  waitForFreshDisplayed,
} from "./fresh-element.ts";

// The exact text the embedded macOS driver produced in the #2559 golden failure.
const STALE_CLICK = 'WebDriverError: A JavaScript exception occurred when running ' +
  '"element/875c98bf-ee96-4856-be55-b5dff5e15d0a/click" with method "POST"';
const STALE_TEXT = 'WebDriverError: A JavaScript exception occurred when running ' +
  '"element/1f63f057-a67c-4813-a0b3-65c8ce4652ee/text" with method "GET"';
const STALE_ENABLED = 'WebDriverError: A JavaScript exception occurred when running ' +
  '"element/52340490-7f37-40c2-894a-e5b48cb459ae/enabled" with method "GET"';
const STALE_SELECTED = 'WebDriverError: A JavaScript exception occurred when running ' +
  '"element/52340490-7f37-40c2-894a-e5b48cb459ae/selected" with method "GET"';

// A poll that behaves like WDIO's waitUntil closely enough for these helpers: run the condition
// until it returns true, or throw timeoutMsg after `maxTries` falsy answers.
function deps(elements: Array<Partial<FreshElement> | null>, maxTries = 20): FreshDeps & { queries: number } {
  const state = {
    queries: 0,
    async query() {
      const el = elements[Math.min(state.queries, elements.length - 1)];
      state.queries += 1;
      return {
        isExisting: async () => el !== null,
        click: async () => undefined,
        getText: async () => "",
        getAttribute: async () => null,
        isEnabled: async () => true,
        isSelected: async () => false,
        isDisplayed: async () => true,
        getValue: async () => "",
        setValue: async () => undefined,
        ...el,
      } as FreshElement;
    },
    async poll(condition: () => Promise<boolean>, options: { timeoutMsg: string }) {
      for (let i = 0; i < maxTries; i += 1) {
        if (await condition()) return true;
      }
      throw new Error(options.timeoutMsg);
    },
  };
  return state;
}

const throws = (text: string) => async () => { throw new Error(text); };

describe("fresh-element helpers (#2559)", () => {
  it("classifies the masked driver exception as stale for reads and pre-dispatch for clicks", () => {
    expect(isStaleOrAbsent(new Error(STALE_TEXT))).toBe(true);
    expect(isStaleOrAbsent(new Error(STALE_CLICK))).toBe(true);
    expect(isPreDispatchClickError(new Error(STALE_CLICK))).toBe(true);
    // A JS exception from some other element command is not a click that failed to dispatch.
    expect(isPreDispatchClickError(new Error(STALE_TEXT))).toBe(false);
    for (const other of ["script timeout", "unknown error: Channel closed", "element click intercepted"]) {
      expect(isPreDispatchClickError(new Error(other))).toBe(false);
      expect(isStaleOrAbsent(new Error(other))).toBe(false);
    }
  });

  it("re-queries and clicks the replacement after a stale click", async () => {
    let clicks = 0;
    const d = deps([{ click: throws(STALE_CLICK) }, { click: async () => { clicks += 1; } }]);
    await freshClick("button.go", { deps: d });
    expect(clicks).toBe(1);
    expect(d.queries).toBe(2);
  });

  it("waits for a missing element rather than failing at once", async () => {
    let clicks = 0;
    const d = deps([null, null, { click: async () => { clicks += 1; } }]);
    await freshClick("button.go", { deps: d });
    expect(clicks).toBe(1);
  });

  it("never retries a click whose error may have come after dispatch", async () => {
    let attempts = 0;
    const d = deps([{ click: async () => { attempts += 1; throw new Error("script timeout"); } }]);
    await expect(freshClick("button.go", { deps: d })).rejects.toThrow("script timeout");
    expect(attempts).toBe(1);
  });

  it("names the target and the last stale error when it times out", async () => {
    const d = deps([{ click: throws(STALE_CLICK) }], 3);
    await expect(freshClick("button.go", { deps: d, what: "Go button", timeout: 1234 }))
      .rejects.toThrow(/Go button \(button\.go\): could not click within 1234 ms; last error: .*element\/.*\/click/);
  });

  it("reads text and attributes from the current element", async () => {
    const d = deps([{ getText: throws(STALE_TEXT) }, { getText: async () => "Running" }]);
    expect(await freshText(".state", { deps: d })).toBe("Running");
    const a = deps([{ getAttribute: throws(STALE_TEXT) }, { getAttribute: async (n: string) => `v-${n}` }]);
    expect(await freshAttr(".toolbar", "aria-label", { deps: a })).toBe("v-aria-label");
  });

  it("rethrows a read error outside the stale class unchanged", async () => {
    const d = deps([{ getText: throws("invalid selector") }]);
    await expect(freshText("::bad", { deps: d })).rejects.toThrow("invalid selector");
    expect(d.queries).toBe(1);
  });

  it("waits for a replacement element to be displayed", async () => {
    const d = deps([{ isDisplayed: throws(STALE_TEXT) }, { isDisplayed: async () => false },
                    { isDisplayed: async () => true }]);
    await waitForFreshDisplayed(".sdl3-running-panel", { deps: d });
    expect(d.queries).toBe(3);
    const never = deps([{ isDisplayed: async () => false }], 3);
    await expect(waitForFreshDisplayed(".sdl3-running-panel", { deps: never, what: "Running Mac controls" }))
      .rejects.toThrow(/Running Mac controls \(\.sdl3-running-panel\): could not see it displayed .*condition not met yet/);
  });

  it("retries stale enabled and disabled reads across re-renders", async () => {
    const enabled = deps([{ isEnabled: throws(STALE_ENABLED) }, { isEnabled: async () => false }]);
    expect(await freshEnabled("[data-action='wizard-next']", { deps: enabled })).toBe(false);
    expect(enabled.queries).toBe(2);

    const disabled = deps([
      { isEnabled: throws(STALE_ENABLED) },
      { isEnabled: async () => true },
      { isEnabled: async () => false },
    ]);
    await waitForFreshDisabled("[data-action='wizard-next']", { deps: disabled });
    expect(disabled.queries).toBe(3);

    const never = deps([{ isEnabled: async () => true }], 3);
    await expect(waitForFreshDisabled("[data-action='wizard-next']", { deps: never, what: "wizard Next" }))
      .rejects.toThrow(/wizard Next \(\[data-action='wizard-next'\]\): could not see it disabled .*condition not met yet/);

    const fatal = deps([{ isEnabled: throws("unknown error: Channel closed") }]);
    await expect(waitForFreshDisabled("[data-action='wizard-next']", { deps: fatal }))
      .rejects.toThrow("Channel closed");
    expect(fatal.queries).toBe(1);
  });

  it("retries stale selected reads and returns the live value", async () => {
    const d = deps([{ isSelected: throws(STALE_SELECTED) }, { isSelected: async () => true }]);
    expect(await freshSelected("#native-nvram", { deps: d })).toBe(true);
    expect(d.queries).toBe(2);
  });
});
