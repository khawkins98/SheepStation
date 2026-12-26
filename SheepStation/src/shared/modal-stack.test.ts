import { afterEach, describe, expect, it, vi } from "vitest";
import { openModal } from "./modal-shell.ts";
import { ModalStack, type ModalStackEntry } from "./modal-stack.ts";

function entry(stack: ModalStack, id: string, log: string[], closeOnSettle = true): ModalStackEntry {
  const self: ModalStackEntry = {
    id,
    settle: () => {
      log.push(`settled:${id}`);
      if (closeOnSettle) stack.close(self);
    },
  };
  return self;
}

describe("ModalStack", () => {
  it("settles the dialog already open under an id before a second one takes it", () => {
    // Regression: the first overlay's DOM was removed but its promise never resolved and its
    // document key listener kept swallowing Tab.
    const stack = new ModalStack();
    const log: string[] = [];
    const first = entry(stack, "rename-modal", log);
    const second = entry(stack, "rename-modal", log);
    stack.open(first);
    stack.open(second);
    expect(log).toEqual(["settled:rename-modal"]);
    expect(stack.depth).toBe(1);
    expect(stack.isTop(second)).toBe(true);
    expect(stack.isTop(first)).toBe(false);
  });

  it("drops a replaced dialog even if its settle does not close it", () => {
    const stack = new ModalStack();
    const log: string[] = [];
    const first = entry(stack, "a", log, false);
    const second = entry(stack, "a", log);
    stack.open(first);
    stack.open(second);
    expect(stack.depth).toBe(1);
    expect(stack.isTop(second)).toBe(true);
  });

  it("leaves a dialog with a different id open underneath and gives keys to the top one only", () => {
    // The MCP consent prompt opens over whatever is on screen: Escape must deny the prompt
    // without also cancelling the dialog under it.
    const stack = new ModalStack();
    const log: string[] = [];
    const under = entry(stack, "delete-confirm", log);
    const consent = entry(stack, "mcp-consent-modal", log);
    stack.open(under);
    stack.open(consent);
    expect(log).toEqual([]);
    expect(stack.isTop(consent)).toBe(true);
    expect(stack.isTop(under)).toBe(false);
    stack.close(consent);
    expect(stack.isTop(under)).toBe(true);
  });

  it("tolerates closing twice and reports nothing as top when empty", () => {
    const stack = new ModalStack();
    const log: string[] = [];
    const only = entry(stack, "a", log);
    stack.open(only);
    stack.close(only);
    stack.close(only);
    expect(stack.depth).toBe(0);
    expect(stack.isTop(only)).toBe(false);
  });
});

describe("openModal customPanel, overlayClass, titleId, queryAll, and listener cleanup", () => {
  afterEach(() => {
    vi.unstubAllGlobals();
  });

  it("renders customPanel with overlayClass/titleId, wires queryAll, and settles replaced modals without leaking keydown", async () => {
    const docListeners = new Map<string, Set<(e: unknown) => void>>();
    const overlaysById = new Map<string, FakeOverlay>();

    interface FakeButton {
      tagName: string;
      dataset: Record<string, string>;
      focused: boolean;
      isConnected: boolean;
      clickListeners: Array<() => void>;
      addEventListener: (type: string, fn: () => void) => void;
      click: () => void;
      focus: () => void;
    }

    interface FakeOverlay {
      id: string;
      className: string;
      attrs: Map<string, string>;
      innerHTML: string;
      buttons: FakeButton[];
      listeners: Map<string, Array<(e: unknown) => void>>;
      setAttribute: (k: string, v: string) => void;
      addEventListener: (type: string, fn: (e: unknown) => void) => void;
      querySelector: (sel: string) => FakeButton | null;
      querySelectorAll: (sel: string) => FakeButton[];
      contains: (node: unknown) => boolean;
      remove: () => void;
    }

    const makeButton = (decision: string): FakeButton => ({
      tagName: "BUTTON",
      dataset: { closeDecision: decision },
      focused: false,
      isConnected: true,
      clickListeners: [],
      addEventListener(type, fn) {
        if (type === "click") this.clickListeners.push(fn);
      },
      click() {
        for (const fn of this.clickListeners) fn();
      },
      focus() {
        this.focused = true;
      },
    });

    const bodyNode = {
      appendChild(overlay: FakeOverlay) {
        overlaysById.set(overlay.id, overlay);
      },
    };

    vi.stubGlobal("document", {
      body: bodyNode,
      activeElement: bodyNode,
      getElementById: (id: string) => overlaysById.get(id) ?? null,
      addEventListener(type: string, fn: (e: unknown) => void) {
        const set = docListeners.get(type) ?? new Set();
        set.add(fn);
        docListeners.set(type, set);
      },
      removeEventListener(type: string, fn: (e: unknown) => void) {
        docListeners.get(type)?.delete(fn);
      },
      createElement() {
        let html = "";
        const overlay: FakeOverlay = {
          id: "",
          className: "",
          attrs: new Map(),
          buttons: [],
          listeners: new Map(),
          get innerHTML() {
            return html;
          },
          set innerHTML(val: string) {
            html = val;
            this.buttons = [...val.matchAll(/data-close-decision="([^"]+)"/g)].map((m) => makeButton(m[1]));
          },
          setAttribute(k, v) {
            this.attrs.set(k, v);
          },
          addEventListener(type, fn) {
            const list = this.listeners.get(type) ?? [];
            list.push(fn);
            this.listeners.set(type, list);
          },
          querySelector(sel: string) {
            const m = sel.match(/\[data-close-decision="([^"]+)"\]/);
            if (m) return this.buttons.find((b) => b.dataset.closeDecision === m[1]) ?? null;
            return null;
          },
          querySelectorAll(sel: string) {
            if (sel === "[data-close-decision]") return this.buttons;
            if (sel.includes("button:not([disabled])")) return this.buttons;
            return [];
          },
          contains: () => true,
          remove() {
            overlaysById.delete(this.id);
          },
        };
        return overlay;
      },
    });

    const openDecision = () =>
      openModal<"keep-running" | "shutdown" | "cancel">({
        id: "console-close-modal",
        overlayClass: "console-close-overlay",
        titleId: "console-close-title",
        describedBy: "console-close-description",
        customPanel: true,
        body: `<div class="modal-panel"><h2 id="console-close-title">Title</h2><button data-close-decision="keep-running">Keep</button><button data-close-decision="shutdown">Shut Down</button><button data-close-decision="cancel">Cancel</button></div>`,
        cancelValue: "cancel",
        busy: () => null,
        wire: (shell) => {
          for (const btn of shell.queryAll<HTMLElement>("[data-close-decision]")) {
            btn.addEventListener("click", () => {
              const value = btn.dataset.closeDecision as "keep-running" | "shutdown" | "cancel";
              if (value === "cancel") shell.cancel();
              else shell.resolveWith(value);
            });
          }
          return shell.query<HTMLElement>('[data-close-decision="keep-running"]');
        },
      });

    const firstPromise = openDecision();
    const firstOverlay = overlaysById.get("console-close-modal")!;
    expect(firstOverlay.className).toBe("modal-overlay console-close-overlay");
    expect(firstOverlay.attrs.get("aria-labelledby")).toBe("console-close-title");
    expect(firstOverlay.attrs.get("aria-describedby")).toBe("console-close-description");
    expect(docListeners.get("keydown")?.size).toBe(1);

    // Opening a second modal with the same id settles the first cleanly and replaces its listener.
    const secondPromise = openDecision();
    expect(await firstPromise).toBe("cancel");
    expect(docListeners.get("keydown")?.size).toBe(1);

    // Clicking "shutdown" resolves the active modal and cleans up the keydown listener.
    const secondOverlay = overlaysById.get("console-close-modal")!;
    secondOverlay.buttons.find((b) => b.dataset.closeDecision === "shutdown")!.click();
    expect(await secondPromise).toBe("shutdown");
    expect(docListeners.get("keydown")?.size ?? 0).toBe(0);
    expect(overlaysById.size).toBe(0);
  });
});
