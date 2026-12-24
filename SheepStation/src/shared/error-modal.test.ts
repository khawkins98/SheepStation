import { beforeAll, describe, expect, it, vi } from "vitest";
import { ERROR_DESCRIBED_BY, enqueueError, errorsDismissed, renderErrorBody } from "./error-modal.ts";

/**
 * Only the queue's arithmetic is testable here. Whether the dialog OPENS, takes focus and
 * answers Enter is a property of the real WKWebView and is gated in
 * `test/webview/specs/dialogs.spec.ts` -- jsdom shares the very absence that produced the
 * bugs this app's dialog seam exists to fix.
 */
describe("the error queue", () => {
  it("keeps errors in the order they happened", () => {
    let pending = enqueueError([], "first");
    pending = enqueueError(pending, "second");
    expect(pending).toEqual(["first", "second"]);
  });

  // A retry loop that fails five times has one thing to say. Five identical dialogs to click
  // through would be its own bug.
  it("collapses a message already waiting", () => {
    const pending = enqueueError(enqueueError([], "same"), "same");
    expect(pending).toEqual(["same"]);
  });

  // The rule is "delayed, never dropped": only an EXACT duplicate still in the queue collapses.
  it("does not collapse a different message", () => {
    const pending = enqueueError(enqueueError([], "one"), "one, slightly different");
    expect(pending).toEqual(["one", "one, slightly different"]);
  });

  it("does not mutate the queue it was given", () => {
    const before: readonly string[] = ["first"];
    enqueueError(before, "second");
    expect(before).toEqual(["first"]);
  });
});

describe("the error dialog body", () => {
  beforeAll(() => {
    // The shared escaper delegates to a text node; the same stub the settings suites use.
    vi.stubGlobal("document", {
      createElement: () => {
        let text = "";
        return {
          set textContent(value: string) { text = value; },
          get innerHTML() {
            return text
              .replaceAll("&", "&amp;")
              .replaceAll("<", "&lt;")
              .replaceAll(">", "&gt;")
              .replaceAll('"', "&quot;");
          },
        };
      },
    });
  });

  it("puts the message first, unchanged, so specs and users can quote it", () => {
    const html = renderErrorBody("Start failed: <no engine>");
    expect(html).toContain('<p class="error-modal__message" id="error-modal-message">Start failed: &lt;no engine&gt;</p>');
    expect(html.indexOf("error-modal__message")).toBeLessThan(html.indexOf("error-modal__next"));
  });

  it("always names a next step, so no error ends on a dead end", () => {
    expect(renderErrorBody("x")).toContain("Help → Create Bug Report…");
  });

  it("keeps the OK button wired through the shell's dismissal hook", () => {
    expect(renderErrorBody("x")).toContain('data-modal="cancel">OK</button>');
  });

  // #2573: the dialog names these ids as its description. A typo on either side leaves the
  // reference dangling and VoiceOver silently drops back to reading only the title.
  it("carries every id the dialog says describes it, message first", () => {
    const html = renderErrorBody("x");
    const ids = ERROR_DESCRIBED_BY.split(" ");
    expect(ids[0]).toBe("error-modal-message");
    for (const id of ids) expect(html).toContain(`id="${id}"`);
  });
});

describe("errorsDismissed", () => {
  // Only the idle case is reachable without a DOM: the waiting case needs a real dialog to be
  // shown and dismissed, which is webview territory like the rest of this seam.
  it("resolves at once when no error is waiting or on screen", async () => {
    await expect(errorsDismissed()).resolves.toBeUndefined();
  });
});
