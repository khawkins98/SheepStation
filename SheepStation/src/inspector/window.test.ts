import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { debugEnvStorageKey, VM_DEBUG_ENV_UPDATED_EVENT } from "../shared/debug-env.ts";

const { invokeMock, emitMock, listenMock, unlistenMock } = vi.hoisted(() => ({
  invokeMock: vi.fn(),
  emitMock: vi.fn(async () => {}),
  listenMock: vi.fn(),
  unlistenMock: vi.fn(),
}));

vi.mock("@tauri-apps/api/core", () => ({
  invoke: invokeMock,
}));

vi.mock("@tauri-apps/api/event", () => ({
  emit: emitMock,
  listen: listenMock,
}));

import { renderInspectorWindow } from "./window.ts";

interface FakeElement {
  id: string;
  value: string;
  innerHTML: string;
  textContent: string;
  listeners: Map<string, Array<(event: { target: FakeElement }) => void>>;
  addEventListener: (type: string, fn: (event: { target: FakeElement }) => void) => void;
  dispatch: (type: string) => void;
  querySelectorAll: () => never[];
}

function makeFakeElement(id: string, value = ""): FakeElement {
  const el: FakeElement = {
    id,
    value,
    innerHTML: "",
    textContent: "",
    listeners: new Map(),
    addEventListener(type, fn) {
      const list = this.listeners.get(type) ?? [];
      list.push(fn);
      this.listeners.set(type, list);
    },
    dispatch(type) {
      for (const fn of this.listeners.get(type) ?? []) {
        fn({ target: this });
      }
    },
    querySelectorAll: () => [],
  };
  return el;
}

describe("Inspector NS_JIT_PROFILE wiring", () => {
  let storageMap: Map<string, string>;
  let appEl: FakeElement;
  let elements: Map<string, FakeElement>;
  let registeredListeners: Map<string, (event: { payload: unknown }) => void>;
  let cleanup: (() => void) | null = null;

  beforeEach(() => {
    vi.useFakeTimers();
    invokeMock.mockReset();
    emitMock.mockClear();
    unlistenMock.mockClear();
    registeredListeners = new Map();
    listenMock.mockImplementation(async (eventName: string, handler: (event: { payload: unknown }) => void) => {
      registeredListeners.set(eventName, handler);
      return unlistenMock;
    });

    storageMap = new Map();
    vi.stubGlobal("localStorage", {
      getItem: (key: string) => storageMap.get(key) ?? null,
      setItem: (key: string, value: string) => { storageMap.set(key, value); },
      removeItem: (key: string) => { storageMap.delete(key); },
    });

    elements = new Map();
    const ensureEl = (id: string) => {
      if (!elements.has(id)) elements.set(id, makeFakeElement(id));
      return elements.get(id)!;
    };

    appEl = makeFakeElement("app");
    Object.defineProperty(appEl, "innerHTML", {
      get() {
        return this._html ?? "";
      },
      set(html: string) {
        this._html = html;
        const selectMatch = html.match(/<select[^>]*id="debug-NS_JIT_PROFILE"[^>]*>([\s\S]*?)<\/select>/);
        const initialValue = selectMatch && /<option value="1" selected>/.test(selectMatch[1]) ? "1" : "";
        ensureEl("debug-NS_JIT_PROFILE").value = initialValue;
      },
    });
    elements.set("app", appEl);
    for (const id of [
      "inspector-rpc-status",
      "insp-guest-state",
      "insp-stats",
      "insp-signals",
      "insp-refresh-profile",
      "insp-hotblocks",
      "insp-refresh-opcmix",
      "insp-opcmix",
      "insp-refresh-heatmap",
      "insp-heatmap",
      "insp-refresh-timing",
      "insp-timing",
      "insp-refresh-fallbacks",
      "insp-fallbacks",
    ]) {
      ensureEl(id);
    }

    vi.stubGlobal("document", {
      getElementById: (id: string) => elements.get(id) ?? null,
      querySelectorAll: () => [],
      querySelector: () => null,
      createElement: () => {
        let text = "";
        return {
          set textContent(v: string) { text = v; },
          get innerHTML() {
            return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;");
          },
        };
      },
    });
  });

  afterEach(() => {
    cleanup?.();
    cleanup = null;
    vi.useRealTimers();
    vi.unstubAllGlobals();
  });

  it("initializes from localStorage, persists changes, preserves sibling keys, and emits vm-debug-env-updated", async () => {
    storageMap.set(
      debugEnvStorageKey("mac-1"),
      JSON.stringify({
        NS_JIT_PROFILE: "1",
        NS_JIT_VERIFY: "1",
        NS_M18_GUEST_VM_OFF: "0",
        NS_M18_VECTOR_LANE: "0",
      }),
    );

    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    await Promise.resolve();

    const select = elements.get("debug-NS_JIT_PROFILE")!;
    expect(select.value).toBe("1");
    expect(appEl.innerHTML).toContain('<label for="debug-NS_JIT_PROFILE">Execution Profiler (B1)</label>');
    expect(appEl.innerHTML).toContain('<option value="1" selected>');

    // Turning off removes only NS_JIT_PROFILE, keeping sibling debug keys and legacy VM pair.
    select.value = "";
    select.dispatch("change");
    expect(JSON.parse(storageMap.get(debugEnvStorageKey("mac-1")) || "{}")).toEqual({
      NS_JIT_VERIFY: "1",
      NS_M18_GUEST_VM_OFF: "0",
      NS_M18_VECTOR_LANE: "0",
    });
    expect(emitMock).toHaveBeenCalledWith(VM_DEBUG_ENV_UPDATED_EVENT, {
      id: "mac-1",
      values: { NS_JIT_VERIFY: "1" },
    });

    // Turning on writes NS_JIT_PROFILE=1 and emits updated map.
    emitMock.mockClear();
    select.value = "1";
    select.dispatch("change");
    expect(JSON.parse(storageMap.get(debugEnvStorageKey("mac-1")) || "{}")).toEqual({
      NS_JIT_VERIFY: "1",
      NS_JIT_PROFILE: "1",
      NS_M18_GUEST_VM_OFF: "0",
      NS_M18_VECTOR_LANE: "0",
    });
    expect(emitMock).toHaveBeenCalledWith(VM_DEBUG_ENV_UPDATED_EVENT, {
      id: "mac-1",
      values: { NS_JIT_VERIFY: "1", NS_JIT_PROFILE: "1" },
    });

    // Cleanup tears down interval and event listener.
    cleanup();
    cleanup = null;
    expect(unlistenMock).toHaveBeenCalledTimes(1);
  });

  it("syncs #debug-NS_JIT_PROFILE on vm-debug-env-updated for this Mac only", async () => {
    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    await Promise.resolve();

    const select = elements.get("debug-NS_JIT_PROFILE")!;
    expect(select.value).toBe("");

    const handler = registeredListeners.get(VM_DEBUG_ENV_UPDATED_EVENT);
    expect(handler).toBeDefined();

    // Events for another Mac must be ignored.
    handler!({ payload: { id: "mac-2", values: { NS_JIT_PROFILE: "1" } } });
    expect(select.value).toBe("");

    // Events for this Mac update the select in place.
    handler!({ payload: { id: "mac-1", values: { NS_JIT_PROFILE: "1" } } });
    expect(select.value).toBe("1");

    handler!({ payload: { id: "mac-1", values: {} } });
    expect(select.value).toBe("");
  });

  it("points profiler guidance to Diagnostics and Inspector Debug tab instead of stale Debug env vars", async () => {
    invokeMock.mockResolvedValue(JSON.stringify({ enabled: false }));
    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    await Promise.resolve();

    expect(appEl.innerHTML).not.toContain("Debug env vars");
    expect(appEl.innerHTML).toContain("enable Execution Profiler in the Debug tab or Settings → Diagnostics");
    expect(appEl.innerHTML).toContain("Syncs with Diagnostics; takes effect on the next Start.");

    elements.get("insp-refresh-profile")!.dispatch("click");
    await vi.waitFor(() => expect(elements.get("insp-hotblocks")!.innerHTML).toContain("Diagnostics or the Debug tab"));
    expect(elements.get("insp-hotblocks")!.innerHTML).not.toContain("Debug env vars");

    invokeMock.mockRejectedValue(new Error("RPC not available"));
    for (const [btnId, targetId] of [
      ["insp-refresh-profile", "insp-hotblocks"],
      ["insp-refresh-opcmix", "insp-opcmix"],
      ["insp-refresh-heatmap", "insp-heatmap"],
      ["insp-refresh-timing", "insp-timing"],
      ["insp-refresh-fallbacks", "insp-fallbacks"],
    ]) {
      elements.get(btnId)!.dispatch("click");
      await vi.waitFor(() => expect(elements.get(targetId)!.innerHTML).toContain("Diagnostics or the Debug tab"));
    }
  });

  it("prefers ui.frontApp over windows[0].title in Guest State and falls back to em-dash on null", async () => {
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "rpc_get_stats") return "blocks=1";
      if (cmd === "rpc_ui_snapshot") {
        return JSON.stringify({
          schemaVersion: 1,
          sysVersion: "9.2.2",
          ticks: 4200,
          screen: { width: 800, height: 600 },
          modalActive: false,
          windows: [{ title: "Desktop", role: "desktop", visible: true }],
          frontApp: "SimpleText",
        });
      }
      if (cmd === "get_vm_inspector") {
        return { stats: {}, signals: [], console: [], registers: null };
      }
      return "";
    });

    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    await vi.advanceTimersByTimeAsync(2000);
    expect(elements.get("insp-guest-state")!.innerHTML).toContain(
      '<span class="inspector-gauge__label">Front</span><span class="inspector-gauge__value">SimpleText</span>',
    );
    expect(elements.get("insp-guest-state")!.innerHTML).not.toContain(
      '<span class="inspector-gauge__label">Front</span><span class="inspector-gauge__value">Desktop</span>',
    );

    // When frontApp is null, show "—" rather than guessing from windows[0].title.
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "rpc_get_stats") return "blocks=1";
      if (cmd === "rpc_ui_snapshot") {
        return JSON.stringify({
          schemaVersion: 1,
          sysVersion: "9.2.2",
          ticks: 4260,
          screen: { width: 800, height: 600 },
          modalActive: false,
          windows: [{ title: "Desktop", role: "desktop", visible: true }],
          frontApp: null,
        });
      }
      if (cmd === "get_vm_inspector") {
        return { stats: {}, signals: [], console: [], registers: null };
      }
      return "";
    });

    await vi.advanceTimersByTimeAsync(2000);
    expect(elements.get("insp-guest-state")!.innerHTML).toContain(
      '<span class="inspector-gauge__label">Front</span><span class="inspector-gauge__value">—</span>',
    );
  });
});
