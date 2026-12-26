import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { store } from "./app-store.ts";
import { setStorageBusyLabel, suspendStorageBusy, withStorageBusy } from "./ui-helpers.ts";

describe("ui-helpers token-stacked storageBusyStack", () => {
  let elementsById: Map<string, { id: string; className: string; innerHTML: string; remove: () => void; setAttribute: () => void; querySelector: () => null }>;
  let renderHook: ReturnType<typeof vi.fn<() => void>>;

  beforeEach(() => {
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    renderHook = vi.fn<() => void>();
    store.hooks.render = renderHook;

    elementsById = new Map();
    vi.stubGlobal("document", {
      body: {
        appendChild: (node: { id: string }) => {
          elementsById.set(node.id, node as never);
        },
      },
      getElementById: (id: string) => elementsById.get(id) ?? null,
      createElement: () => {
        let text = "";
        const node = {
          id: "",
          className: "",
          innerHTML: "",
          set textContent(value: string) { text = value; },
          get textContent() { return text; },
          setAttribute: () => {},
          querySelector: () => null,
          remove() {
            elementsById.delete(this.id);
          },
        };
        return node;
      },
    });
  });

  afterEach(() => {
    store.storageBusyStack.length = 0;
    store.storageBusySuspendedCount = 0;
    store.storageBusy = null;
    vi.unstubAllGlobals();
  });

  it("restores the parent busy entry when nested operations finish LIFO", async () => {
    let innerLabelDuringRun = "";
    let outerLabelAfterInner = "";

    await withStorageBusy("vm-1", "Outer task", async () => {
      expect(store.storageBusy?.label).toBe("Outer task");
      await withStorageBusy("vm-1", "Inner task", async () => {
        innerLabelDuringRun = store.storageBusy?.label ?? "";
      });
      outerLabelAfterInner = store.storageBusy?.label ?? "";
    });

    expect(innerLabelDuringRun).toBe("Inner task");
    expect(outerLabelAfterInner).toBe("Outer task");
    expect(store.storageBusy).toBeNull();
    expect(store.storageBusyStack).toHaveLength(0);
    expect(elementsById.has("storage-busy")).toBe(false);
  });

  it("keeps the remaining busy entry active when overlapping operations finish out of order", async () => {
    let finishFirst!: () => void;
    let finishSecond!: () => void;

    const first = withStorageBusy("vm-1", "First task", () => new Promise<void>((r) => { finishFirst = r; }));
    expect(store.storageBusy?.label).toBe("First task");

    const second = withStorageBusy("vm-2", "Second task", () => new Promise<void>((r) => { finishSecond = r; }));
    expect(store.storageBusy?.label).toBe("Second task");
    expect(store.storageBusyStack).toHaveLength(2);

    // First finishes before Second: Second must remain active on top.
    finishFirst();
    await first;
    expect(store.storageBusy?.label).toBe("Second task");
    expect(store.storageBusy?.vmId).toBe("vm-2");
    expect(store.storageBusyStack).toHaveLength(1);
    expect(elementsById.has("storage-busy")).toBe(true);

    finishSecond();
    await second;
    expect(store.storageBusy).toBeNull();
    expect(store.storageBusyStack).toHaveLength(0);
    expect(elementsById.has("storage-busy")).toBe(false);
  });

  it("updates the top stack entry via setStorageBusyLabel and restores live stack top after suspendStorageBusy", async () => {
    let finishOuter!: () => void;
    const outer = withStorageBusy("vm-1", "Initial label", () => new Promise<void>((r) => { finishOuter = r; }), "Initial detail");

    setStorageBusyLabel("Updated label", "Updated detail");
    expect(store.storageBusy?.label).toBe("Updated label");
    expect(store.storageBusy?.detail).toBe("Updated detail");

    await suspendStorageBusy(async () => {
      expect(store.storageBusy).toBeNull();
      expect(elementsById.has("storage-busy")).toBe(false);
      // Even if the outer task finishes while suspended, resuming must reflect the live stack.
      finishOuter();
      await outer;
    });

    expect(store.storageBusy).toBeNull();
    expect(store.storageBusyStack).toHaveLength(0);
    expect(store.storageBusySuspendedCount).toBe(0);
  });
});
