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

vi.mock("@tauri-apps/plugin-dialog", () => ({
  open: vi.fn(async () => "/tmp/bad.sheepshaver-profile"),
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

  it("escapes untrusted HTML payloads in opcode mix, fallbacks, and guest UI snapshot fields", async () => {
    const xss = `<img src=x onerror="alert(1)">`;
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "rpc_get_stats") return "blocks=1";
      if (cmd === "rpc_get_opcode_mix") {
        return JSON.stringify({
          enabled: true,
          opcodes: [{ opc: xss, name: "add", count: 10, pct: 50.0 }],
        });
      }
      if (cmd === "rpc_get_fallbacks") {
        return JSON.stringify({
          enabled: true,
          total: 1,
          uniqueBlocks: 1,
          blocks: [{ pc: "0x5000", count: 1, opcode: "mfspr", primary: xss, xo: xss }],
        });
      }
      if (cmd === "rpc_ui_snapshot") {
        return JSON.stringify({
          schemaVersion: 1,
          sysVersion: "9.2.2",
          ticks: xss,
          screen: { width: xss, height: "<svg onload=alert(2)>" },
          modalActive: false,
          windows: [
            {
              title: "Desktop",
              role: "desktop",
              bounds: { x: xss, y: "<b>2</b>", w: 800, h: "<script>" },
              visible: true,
            },
          ],
          frontApp: "Finder",
        });
      }
      if (cmd === "get_vm_inspector") {
        return { stats: {}, signals: [], log_tail: [] };
      }
      return "";
    });

    cleanup = renderInspectorWindow("mac-1", "Test Mac");

    elements.get("insp-refresh-opcmix")!.dispatch("click");
    await vi.waitFor(() => expect(elements.get("insp-opcmix")!.innerHTML).toContain("&lt;img"));
    expect(elements.get("insp-opcmix")!.innerHTML).not.toContain("<img");

    elements.get("insp-refresh-fallbacks")!.dispatch("click");
    await vi.waitFor(() => expect(elements.get("insp-fallbacks")!.innerHTML).toContain("op&lt;img"));
    expect(elements.get("insp-fallbacks")!.innerHTML).not.toContain("<img");

    await vi.advanceTimersByTimeAsync(2000);
    const guestHtml = elements.get("insp-guest-state")!.innerHTML;
    expect(guestHtml).toContain("&lt;img");
    expect(guestHtml).toContain("&lt;svg");
    expect(guestHtml).toContain("&lt;b&gt;2&lt;/b&gt;");
    expect(guestHtml).toContain("&lt;script&gt;");
    expect(guestHtml).not.toContain("<img");
    expect(guestHtml).not.toContain("<svg");
    expect(guestHtml).not.toContain("<b>2</b>");
    expect(guestHtml).not.toContain("<script>");
  });

  it("escapes XSS strings in profiler .total / .uniqueBlocks / .count fields and preserves ticks=0", async () => {
    const xss = `<img src=x onerror="alert(1)">`;
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "rpc_get_stats") return "blocks=1";
      if (cmd === "rpc_get_profile") {
        return JSON.stringify({
          enabled: true,
          total: xss,
          uniqueBlocks: xss,
          blocks: [{ pc: "0x5000", count: xss, pct: 50.0 }],
        });
      }
      if (cmd === "rpc_get_opcode_mix") {
        return JSON.stringify({
          enabled: true,
          opcodes: [{ opc: "31", name: "add", count: xss, pct: 50.0 }],
        });
      }
      if (cmd === "rpc_get_heatmap") {
        return JSON.stringify({
          enabled: true,
          regions: [{ base: "0x10000000", label: "RAM", count: xss, pct: 50.0 }],
        });
      }
      if (cmd === "rpc_get_timing") {
        return JSON.stringify({
          enabled: true,
          totalTimeNs: 1_000_000,
          blocks: [{ pc: "0x5000", timeNs: 1_000_000, pct: 50.0, count: xss, avgNs: 100 }],
        });
      }
      if (cmd === "rpc_get_fallbacks") {
        return JSON.stringify({
          enabled: true,
          total: xss,
          uniqueBlocks: xss,
          blocks: [{ pc: "0x5000", count: xss, opcode: "mfspr", primary: "31", xo: "339" }],
        });
      }
      if (cmd === "rpc_ui_snapshot") {
        return JSON.stringify({
          schemaVersion: 1,
          sysVersion: "9.2.2",
          ticks: 0,
          screen: { width: 800, height: 600 },
          modalActive: false,
          windows: [],
          frontApp: "Finder",
        });
      }
      if (cmd === "get_vm_inspector") {
        return { stats: {}, signals: [], log_tail: [] };
      }
      return "";
    });

    const flameEl = makeFakeElement("insp-flame");
    elements.set("insp-flame", flameEl);
    cleanup = renderInspectorWindow("mac-1", "Test Mac");

    for (const [btnId, targetId] of [
      ["insp-refresh-profile", "insp-hotblocks"],
      ["insp-refresh-opcmix", "insp-opcmix"],
      ["insp-refresh-heatmap", "insp-heatmap"],
      ["insp-refresh-timing", "insp-timing"],
      ["insp-refresh-fallbacks", "insp-fallbacks"],
    ]) {
      elements.get(btnId)!.dispatch("click");
      await vi.waitFor(() => expect(elements.get(targetId)!.innerHTML).toContain("&lt;img"));
      expect(elements.get(targetId)!.innerHTML).not.toContain("<img");
    }
    expect(flameEl.innerHTML).toContain("&lt;img");
    expect(flameEl.innerHTML).not.toContain("<img");

    await vi.advanceTimersByTimeAsync(2000);
    expect(elements.get("insp-guest-state")!.innerHTML).toContain(
      '<span class="inspector-gauge__label">Ticks</span><span class="inspector-gauge__value">0</span>',
    );
  });

  it("handles malformed loaded session arrays and escapes vmName in renderLoadedSession", async () => {
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "plugin:dialog|open") return "/tmp/bad.sheepshaver-profile";
      if (cmd === "read_file_contents") {
        return JSON.stringify({
          vmId: "mac-1",
          vmName: `<img src=x onerror="alert(1)">`,
          startTime: 1000,
          endTime: 3500,
          events: "not-an-array",
          statsSnapshots: null,
        });
      }
      return "";
    });

    const loadBtn = makeFakeElement("inspector-load-session");
    const infoEl = makeFakeElement("insp-session-info");
    elements.set("inspector-load-session", loadBtn);
    elements.set("insp-session-info", infoEl);

    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    loadBtn.dispatch("click");
    await vi.waitFor(() => expect(infoEl.innerHTML).toContain("&lt;img"));
    expect(infoEl.innerHTML).not.toContain("<img");
    expect(infoEl.innerHTML).toContain("0 events · 0 stats snapshots");
  });

  it("validates malformed compare sessions and escapes counts/values without throwing", async () => {
    const xss = `<img src=x onerror="alert(1)">`;
    let loadCount = 0;
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "read_file_contents") {
        loadCount += 1;
        if (loadCount === 1) {
          return JSON.stringify({
            vmId: "mac-a",
            vmName: "Baseline",
            startTime: 1000,
            endTime: 4000,
            events: { length: xss },
            statsSnapshots: { length: xss },
          });
        }
        return JSON.stringify({
          vmId: "mac-b",
          vmName: "Changed",
          startTime: 2000,
          endTime: 6500,
          events: [{ ts: 2500, kind: "sig", payload: "ok" }],
          statsSnapshots: [{ ts: 3000, stats: { blocks: xss, rate: "1.5" } }],
        });
      }
      return "";
    });

    const compareABtn = makeFakeElement("insp-compare-a");
    const compareBBtn = makeFakeElement("insp-compare-b");
    const compareALabel = makeFakeElement("insp-compare-a-label");
    const compareBLabel = makeFakeElement("insp-compare-b-label");
    const compareResult = makeFakeElement("insp-compare-result");
    elements.set("insp-compare-a", compareABtn);
    elements.set("insp-compare-b", compareBBtn);
    elements.set("insp-compare-a-label", compareALabel);
    elements.set("insp-compare-b-label", compareBLabel);
    elements.set("insp-compare-result", compareResult);

    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    compareABtn.dispatch("click");
    await vi.waitFor(() => expect(compareALabel.textContent).toContain("Baseline"));
    compareBBtn.dispatch("click");
    await vi.waitFor(() => expect(compareResult.innerHTML).toContain("Duration"));

    expect(compareResult.innerHTML).not.toContain("<img");
    expect(compareResult.innerHTML).toContain("&lt;img");
    expect(compareResult.innerHTML).toContain("3.0s");
    expect(compareResult.innerHTML).toContain("4.5s");
  });

  it("rejects non-array ui.windows in rpc_ui_snapshot poll without HTML injection", async () => {
    const xss = `<img src=x onerror="alert(1)">`;
    invokeMock.mockImplementation(async (cmd: string) => {
      if (cmd === "rpc_get_stats") return "blocks=10";
      if (cmd === "rpc_ui_snapshot") {
        return JSON.stringify({
          schemaVersion: 1,
          sysVersion: "9.2.2",
          ticks: 42,
          screen: { width: 800, height: 600 },
          modalActive: false,
          windows: { length: xss },
          frontApp: "Finder",
        });
      }
      if (cmd === "get_vm_inspector") {
        return { stats: {}, signals: [], log_tail: [] };
      }
      return "";
    });

    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    await vi.advanceTimersByTimeAsync(2000);

    const guestHtml = elements.get("insp-guest-state")!.innerHTML;
    expect(guestHtml).toContain('<span class="inspector-gauge__label">Windows</span><span class="inspector-gauge__value">0</span>');
    expect(guestHtml).not.toContain("<img");
  });

  it("prevents overlapping poll ticks while an earlier poll is still in flight", async () => {
    let statsCalls = 0;
    let releaseStats!: (value: string) => void;
    invokeMock.mockImplementation((cmd: string) => {
      if (cmd === "rpc_get_stats") {
        statsCalls += 1;
        return new Promise<string>((resolve) => {
          releaseStats = resolve;
        });
      }
      if (cmd === "get_vm_inspector") {
        return Promise.resolve({ stats: {}, signals: [], log_tail: [] });
      }
      return Promise.resolve("");
    });

    cleanup = renderInspectorWindow("mac-1", "Test Mac");
    await vi.advanceTimersByTimeAsync(2000);
    expect(statsCalls).toBe(1);

    // Next interval fires while first poll is still awaiting rpc_get_stats.
    await vi.advanceTimersByTimeAsync(2000);
    expect(statsCalls).toBe(1);

    // Completing the first poll allows the next tick to run.
    releaseStats("blocks=1");
    await Promise.resolve();
    await Promise.resolve();
    await vi.advanceTimersByTimeAsync(2000);
    expect(statsCalls).toBe(2);
  });
});

interface DomNode {
  tag: string;
  id: string;
  attrs: Map<string, string>;
  children: DomNode[];
  parent: DomNode | null;
  style: Record<string, string>;
  value: string;
  focused: boolean;
  classList: {
    add: (...cls: string[]) => void;
    remove: (...cls: string[]) => void;
    toggle: (cls: string, force?: boolean) => void;
    contains: (cls: string) => boolean;
  };
  dataset: Record<string, string>;
  getAttribute: (name: string) => string | null;
  setAttribute: (name: string, value: string) => void;
  hasAttribute: (name: string) => boolean;
  removeAttribute: (name: string) => void;
  addEventListener: (type: string, fn: (event: Record<string, unknown>) => void) => void;
  dispatch: (type: string, extra?: Record<string, unknown>) => void;
  focus: () => void;
  querySelectorAll: (selector: string) => DomNode[];
  querySelector: (selector: string) => DomNode | null;
  closest: (selector: string) => DomNode | null;
  innerHTML: string;
  textContent: string;
}

function parseMiniDom(html: string): DomNode {
  const VOID_TAGS = new Set(["input", "br", "hr", "img", "meta", "link"]);
  const makeNode = (tag: string, attrs: Map<string, string>, parent: DomNode | null): DomNode => {
    const listeners = new Map<string, Array<(event: Record<string, unknown>) => void>>();
    const classSet = new Set((attrs.get("class") ?? "").split(/\s+/).filter(Boolean));
    const syncClass = () => {
      if (classSet.size > 0) attrs.set("class", [...classSet].join(" "));
      else attrs.delete("class");
    };
    const styleObj: Record<string, string> = {};
    for (const part of (attrs.get("style") ?? "").split(";")) {
      const idx = part.indexOf(":");
      if (idx > 0) styleObj[part.slice(0, idx).trim()] = part.slice(idx + 1).trim();
    }
    const dataset: Record<string, string> = {};
    for (const [k, v] of attrs) {
      if (k.startsWith("data-")) {
        const camel = k.slice(5).replace(/-([a-z])/g, (_, c: string) => c.toUpperCase());
        dataset[camel] = v;
      }
    }
    const node: DomNode = {
      tag: tag.toLowerCase(),
      get id() {
        return attrs.get("id") ?? "";
      },
      set id(val: string) {
        attrs.set("id", val);
      },
      attrs,
      children: [],
      parent,
      style: styleObj,
      value: attrs.get("value") ?? "",
      focused: false,
      classList: {
        add: (...cls) => {
          for (const c of cls) classSet.add(c);
          syncClass();
        },
        remove: (...cls) => {
          for (const c of cls) classSet.delete(c);
          syncClass();
        },
        toggle: (cls, force) => {
          const on = force !== undefined ? force : !classSet.has(cls);
          if (on) classSet.add(cls);
          else classSet.delete(cls);
          syncClass();
        },
        contains: (cls) => classSet.has(cls),
      },
      dataset,
      getAttribute: (name) => (name === "class" ? (classSet.size ? [...classSet].join(" ") : null) : attrs.get(name) ?? null),
      setAttribute: (name, value) => {
        attrs.set(name, String(value));
        if (name === "class") {
          classSet.clear();
          for (const c of String(value).split(/\s+/).filter(Boolean)) classSet.add(c);
        }
      },
      hasAttribute: (name) => attrs.has(name),
      removeAttribute: (name) => {
        attrs.delete(name);
      },
      addEventListener: (type, fn) => {
        const list = listeners.get(type) ?? [];
        list.push(fn);
        listeners.set(type, list);
      },
      dispatch: (type, extra = {}) => {
        const event: Record<string, unknown> = {
          target: node,
          preventDefault: () => {
            event.defaultPrevented = true;
          },
          defaultPrevented: false,
          ...extra,
        };
        let cur: DomNode | null = node;
        while (cur) {
          for (const fn of listenersFor(cur, type)) fn(event);
          cur = cur.parent;
        }
      },
      focus: () => {
        node.focused = true;
      },
      querySelectorAll: (selector) => collectMatches(node, selector),
      querySelector: (selector) => collectMatches(node, selector)[0] ?? null,
      closest: (selector) => {
        let cur: DomNode | null = node;
        while (cur) {
          if (matchesSimpleSelector(cur, selector)) return cur;
          cur = cur.parent;
        }
        return null;
      },
      innerHTML: "",
      textContent: "",
    };
    const listenersMap = listeners;
    function listenersFor(target: DomNode, type: string): Array<(event: Record<string, unknown>) => void> {
      return target === node ? (listenersMap.get(type) ?? []) : (target as unknown as { _listeners?: Map<string, Array<(e: Record<string, unknown>) => void>> })._listeners?.get(type) ?? [];
    }
    (node as unknown as { _listeners: Map<string, Array<(e: Record<string, unknown>) => void>> })._listeners = listenersMap;
    return node;
  };

  function matchesSimpleSelector(node: DomNode, selector: string): boolean {
    const trimmed = selector.trim();
    if (trimmed.startsWith("#")) return node.attrs.get("id") === trimmed.slice(1);
    if (trimmed.startsWith(".")) return node.classList.contains(trimmed.slice(1));
    const attrEq = trimmed.match(/^\[([a-zA-Z0-9_-]+)="([^"]*)"\]$/);
    if (attrEq) return node.getAttribute(attrEq[1]) === attrEq[2];
    const attrPresent = trimmed.match(/^\[([a-zA-Z0-9_-]+)\]$/);
    if (attrPresent) return node.hasAttribute(attrPresent[1]);
    return node.tag === trimmed.toLowerCase();
  }

  function collectMatches(root: DomNode, selector: string): DomNode[] {
    const out: DomNode[] = [];
    const visit = (n: DomNode) => {
      for (const child of n.children) {
        if (matchesSimpleSelector(child, selector)) out.push(child);
        visit(child);
      }
    };
    visit(root);
    return out;
  }

  const root = makeNode("div", new Map([["id", "app"]]), null);
  const stack: DomNode[] = [root];
  const tokenRe = /<(\/?)([a-zA-Z0-9-]+)([^>]*)>/g;
  let match: RegExpExecArray | null;
  while ((match = tokenRe.exec(html)) !== null) {
    const [, closing, tag, rawAttrs] = match;
    const lower = tag.toLowerCase();
    if (closing) {
      for (let i = stack.length - 1; i >= 1; i--) {
        if (stack[i].tag === lower) {
          stack.length = i;
          break;
        }
      }
      continue;
    }
    const attrs = new Map<string, string>();
    const attrRe = /([a-zA-Z0-9_-]+)(?:="([^"]*)")?/g;
    let a: RegExpExecArray | null;
    while ((a = attrRe.exec(rawAttrs)) !== null) {
      attrs.set(a[1], a[2] ?? "");
    }
    const parent = stack[stack.length - 1];
    const el = makeNode(lower, attrs, parent);
    parent.children.push(el);
    if (!VOID_TAGS.has(lower) && !rawAttrs.trim().endsWith("/")) {
      stack.push(el);
    }
  }
  return root;
}

describe("Inspector tablist accessibility", () => {
  let cleanup: (() => void) | null = null;

  afterEach(() => {
    cleanup?.();
    cleanup = null;
    vi.useRealTimers();
    vi.unstubAllGlobals();
  });

  it("renders WAI-ARIA tablist/tab/tabpanel attributes with roving tabindex and arrow-key navigation", () => {
    vi.useFakeTimers();
    invokeMock.mockReset();
    listenMock.mockResolvedValue(unlistenMock);
    vi.stubGlobal("localStorage", {
      getItem: () => null,
      setItem: () => {},
      removeItem: () => {},
    });

    let root = parseMiniDom("");
    const appProxy: Record<string, unknown> = {
      get innerHTML() {
        return root.innerHTML;
      },
      set innerHTML(html: string) {
        root = parseMiniDom(html);
        root.innerHTML = html;
      },
      querySelectorAll: (sel: string) => root.querySelectorAll(sel),
      querySelector: (sel: string) => root.querySelector(sel),
    };

    vi.stubGlobal("document", {
      getElementById: (id: string) => (id === "app" ? appProxy : root.querySelector(`#${id}`)),
      querySelectorAll: (sel: string) => root.querySelectorAll(sel),
      querySelector: (sel: string) => root.querySelector(sel),
      createElement: () => ({
        _t: "",
        set textContent(v: string) { this._t = v; },
        get innerHTML() { return this._t; },
      }),
    });

    cleanup = renderInspectorWindow("mac-1", "Test Mac");

    const tablist = root.querySelector('[role="tablist"]');
    expect(tablist).not.toBeNull();
    const tabs = root.querySelectorAll(".inspector-toolbar__tab");
    expect(tabs.length).toBe(9);

    // Initial active tab is Overview: role="tab", aria-selected="true", tabindex="0", aria-controls="panel-overview"
    expect(tabs[0].getAttribute("role")).toBe("tab");
    expect(tabs[0].getAttribute("aria-selected")).toBe("true");
    expect(tabs[0].getAttribute("tabindex")).toBe("0");
    expect(tabs[0].getAttribute("aria-controls")).toBe("panel-overview");
    expect(tabs[0].getAttribute("id")).toBeTruthy();

    for (let i = 1; i < tabs.length; i++) {
      expect(tabs[i].getAttribute("role")).toBe("tab");
      expect(tabs[i].getAttribute("aria-selected")).toBe("false");
      expect(tabs[i].getAttribute("tabindex")).toBe("-1");
      expect(tabs[i].getAttribute("aria-controls")).toBe(`panel-${tabs[i].dataset.panel}`);
    }

    const panels = root.querySelectorAll(".inspector-panel");
    expect(panels.length).toBe(9);
    for (let i = 0; i < panels.length; i++) {
      expect(panels[i].getAttribute("role")).toBe("tabpanel");
      expect(panels[i].getAttribute("aria-labelledby")).toBe(tabs[i].getAttribute("id"));
    }

    // ArrowRight moves to Timeline, updates roving tabindex and aria-selected, shows panel, and focuses tab.
    tabs[0].dispatch("keydown", { key: "ArrowRight" });
    expect(tabs[0].getAttribute("aria-selected")).toBe("false");
    expect(tabs[0].getAttribute("tabindex")).toBe("-1");
    expect(tabs[1].getAttribute("aria-selected")).toBe("true");
    expect(tabs[1].getAttribute("tabindex")).toBe("0");
    expect(tabs[1].focused).toBe(true);
    expect(panels[0].style.display).toBe("none");
    expect(panels[1].style.display).toBe("");

    // End jumps to the last tab (Debug).
    tabs[1].dispatch("keydown", { key: "End" });
    const last = tabs.length - 1;
    expect(tabs[last].getAttribute("aria-selected")).toBe("true");
    expect(tabs[last].getAttribute("tabindex")).toBe("0");
    expect(tabs[last].focused).toBe(true);
    expect(panels[last].style.display).toBe("");

    // ArrowRight from last wraps to first (Overview).
    tabs[last].dispatch("keydown", { key: "ArrowRight" });
    expect(tabs[0].getAttribute("aria-selected")).toBe("true");
    expect(tabs[0].getAttribute("tabindex")).toBe("0");
    expect(tabs[0].focused).toBe(true);

    // ArrowLeft from first wraps to last (Debug).
    tabs[0].dispatch("keydown", { key: "ArrowLeft" });
    expect(tabs[last].getAttribute("aria-selected")).toBe("true");
    expect(tabs[last].getAttribute("tabindex")).toBe("0");

    // Home jumps back to first (Overview).
    tabs[last].dispatch("keydown", { key: "Home" });
    expect(tabs[0].getAttribute("aria-selected")).toBe("true");
    expect(tabs[0].getAttribute("tabindex")).toBe("0");
    expect(tabs[0].focused).toBe(true);
  });
});
