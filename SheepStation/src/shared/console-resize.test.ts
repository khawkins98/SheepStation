import { describe, expect, it, vi } from "vitest";
import { ConsoleResizeCoordinator, mayRequestDisplayResize, parseDisplayResizeState, type DisplayResizeState } from "./console-resize.ts";

const state = (phase: DisplayResizeState["phase"], sequence = 1): DisplayResizeState => ({
  sequence, phase, viewportWidth: 900, viewportHeight: 700, currentWidth: 640,
  currentHeight: 480, targetWidth: 800, targetHeight: 600, depth: 130, error: 0,
});
const flush = async () => { for (let i = 0; i < 20; i++) await Promise.resolve(); };

function setup(approve = true) {
  const updates: Array<DisplayResizeState | null> = [];
  const rpc = vi.fn(async (action: number, _ticket: number, _width?: number, _height?: number) =>
    state(action === 1 ? "ready" : action === 2 ? "queued" : action === 3 ? "cancelled" : "complete"));
  const askApproval = vi.fn(async (_plan: DisplayResizeState, _signal: AbortSignal) => approve);
  const fail = vi.fn();
  const deps = { rpc, askApproval, fail, update: (s: DisplayResizeState | null) => updates.push(s),
    current: () => true, sleep: async (_ms: number) => {} };
  return { deps, rpc, askApproval, fail, updates };
}

describe("explicit Console screen changes", () => {
  it("allows explicit Browse under drag lock without allowing automatic changes or stopped Macs", () => {
    expect(mayRequestDisplayResize(true, true, true)).toBe(true);
    expect(mayRequestDisplayResize(true, true, false)).toBe(false);
    expect(mayRequestDisplayResize(true, false, false)).toBe(true);
    expect(mayRequestDisplayResize(false, false, true)).toBe(false);
    expect(mayRequestDisplayResize(false, true, true)).toBe(false);
  });

  it("manual Browse cancellation never sends confirmation or changes guest mode", async () => {
    const t = setup(false);
    t.rpc.mockImplementation(async (action) => state(action === 4 ? "ready" : "cancelled"));
    new ConsoleResizeCoordinator(t.deps).request(902, 702, true);
    await flush();
    expect(t.rpc.mock.calls.map(([action]) => action)).toEqual([4, 3]);
    expect(t.askApproval).toHaveBeenCalledTimes(1);
    expect(t.fail).not.toHaveBeenCalled();
  });

  it("refuses malformed or unqualified proposals before interpolation or confirmation", () => {
    expect(parseDisplayResizeState(JSON.stringify(state("ready"))).targetWidth).toBe(800);
    for (const bad of [{}, { ...state("ready"), sequence: -1 },
      { ...state("ready"), phase: "invented" }, { ...state("ready"), targetWidth: "<script>" },
      { ...state("ready"), targetWidth: 100 }, { ...state("ready"), currentHeight: 0 }]) {
      expect(() => parseDisplayResizeState(JSON.stringify(bad))).toThrow("invalid screen-change status");
    }
    expect(() => parseDisplayResizeState("")).toThrow("invalid screen-change status");
  });
  it("Cancel never sends confirmation or changes the guest", async () => {
    const t = setup(false); new ConsoleResizeCoordinator(t.deps).request(900, 700); await flush();
    expect(t.askApproval).toHaveBeenCalledWith(expect.objectContaining({ targetWidth: 800, targetHeight: 600 }), expect.any(AbortSignal));
    expect(t.rpc.mock.calls.map(([action]) => action)).toEqual([1, 3]);
    expect(t.fail).not.toHaveBeenCalled();
  });

  it("does not prompt for a drag that keeps the current offered mode", async () => {
    const t = setup(); t.rpc.mockResolvedValue(state("unchanged"));
    new ConsoleResizeCoordinator(t.deps).request(900, 700); await flush();
    expect(t.askApproval).not.toHaveBeenCalled(); expect(t.rpc).toHaveBeenCalledTimes(1);
  });

  it("requires a fresh confirmation for each actual resolution change", async () => {
    const t = setup(); const c = new ConsoleResizeCoordinator(t.deps);
    c.request(900, 700); await flush(); c.request(1100, 800); await flush();
    expect(t.askApproval).toHaveBeenCalledTimes(2);
    expect(t.rpc.mock.calls.filter(([action]) => action === 2)).toHaveLength(2);
    expect(t.updates[t.updates.length - 1]).toBeNull();
  });

  it("keeps feedback until genuine End completion, including deferred redraw", async () => {
    const t = setup(); let finish = false; let resume: (() => void) | undefined;
    t.deps.sleep = () => new Promise<void>((resolve) => { resume = resolve; });
    t.rpc.mockImplementation(async (action) => state(action === 1 ? "ready" : action === 2 ? "queued" : finish ? "complete" : "deferred"));
    new ConsoleResizeCoordinator(t.deps).request(900, 700); await flush();
    resume!(); await flush();
    expect(t.updates[t.updates.length - 1]?.phase).toBe("deferred");
    finish = true; resume!(); await flush();
    expect(t.updates[t.updates.length - 1]).toBeNull();
  });

  it("a newer drag aborts the old dialog and cannot reuse its Yes", async () => {
    const t = setup(); let oldChoice: ((yes: boolean) => void) | undefined;
    t.askApproval.mockImplementationOnce((_plan, signal) => new Promise<boolean>((resolve) => {
      oldChoice = resolve; signal.addEventListener("abort", () => resolve(false));
    }));
    const c = new ConsoleResizeCoordinator(t.deps); c.request(900, 700); await flush();
    c.request(1100, 800); oldChoice!(true); await flush();
    expect(t.askApproval).toHaveBeenCalledTimes(2);
    expect(t.rpc.mock.calls.filter(([action]) => action === 2)).toHaveLength(1);
  });

  it("a drag arriving during Browse cancellation keeps its newer viewport", async () => {
    const t = setup();
    let sequence = 0;
    let releaseCancel: (() => void) | undefined;
    const rpc = vi.fn(async (action: number, ticket: number, width?: number, height?: number) => {
      if (action === 1 || action === 4) return {
        ...state("ready", ++sequence), viewportWidth: width!, viewportHeight: height!,
      };
      if (action === 3 && ticket === 1) return new Promise<DisplayResizeState>((resolve) => {
        releaseCancel = () => resolve(state("cancelled", ticket));
      });
      return state("cancelled", ticket);
    });
    let approvals = 0;
    const askApproval = vi.fn(async (_plan: DisplayResizeState, _signal: AbortSignal): Promise<boolean | "browse"> => ++approvals === 1 ? "browse" : false);
    const c = new ConsoleResizeCoordinator({ ...t.deps, rpc, askApproval });
    c.request(900, 700); await flush();
    expect(releaseCancel).toBeDefined(); // Browse is waiting for the old ticket's real reply.
    c.request(1100, 800); await flush();
    releaseCancel!(); await flush();
    expect(rpc.mock.calls.filter(([action]) => action === 1 || action === 4))
      .toEqual([[1, 0, 900, 700], [1, 0, 1100, 800]]);
    expect(askApproval).toHaveBeenCalledTimes(2);
    expect(askApproval.mock.calls[1][0]).toMatchObject({ viewportWidth: 1100, viewportHeight: 800 });
    expect(rpc.mock.calls.filter(([action]) => action === 2)).toHaveLength(0);
    expect(t.fail).not.toHaveBeenCalled();
    c.dispose();
  });

  it("teardown cancels the proposal and prevents stale approval", async () => {
    const t = setup(); let approve: ((yes: boolean) => void) | undefined;
    t.askApproval.mockImplementation(() => new Promise<boolean>((resolve) => { approve = resolve; }));
    const c = new ConsoleResizeCoordinator(t.deps); c.request(900, 700); await flush();
    c.dispose(); approve!(true); await flush();
    expect(t.rpc.mock.calls.filter(([action]) => action === 2)).toHaveLength(0);
  });

  it("lost confirmation replies stay unknown, never falsely complete", async () => {
    const t = setup(); let resume: (() => void) | undefined;
    t.deps.sleep = () => new Promise<void>((resolve) => { resume = resolve; });
    t.rpc.mockImplementation(async (action) => {
      if (action === 2) throw new Error("connection lost"); return state(action === 0 ? "complete" : "ready");
    });
    new ConsoleResizeCoordinator(t.deps).request(900, 700); await flush();
    expect(t.updates[t.updates.length - 1]?.phase).toBe("unknown"); expect(t.fail).toHaveBeenCalledTimes(1);
    resume!(); await flush();
    expect(t.updates[t.updates.length - 1]).toBeNull();
    expect(t.rpc.mock.calls.filter(([action]) => action === 2)).toHaveLength(1);
  });

  it("a genuine stale-proposal refusal clears progress without claiming success", async () => {
    const t = setup(); t.rpc.mockImplementation(async (action) => action === 2
      ? { ...state("refused"), error: -4 } : state("ready"));
    new ConsoleResizeCoordinator(t.deps).request(900, 700); await flush();
    expect(t.updates[t.updates.length - 1]).toBeNull();
    expect(t.fail).toHaveBeenCalledWith(expect.stringContaining("available resolution changed"));
  });
});


describe("explicit size selection", () => {
  it("binds the selected geometry to confirmation and accepts keeping the current mode", async () => {
    const t = setup();
    const rpc = vi.fn(async (action: number, _ticket: number, _w?: number, _h?: number) => state(action === 4 ? "ready" : "unchanged"));
    const askApproval = vi.fn(async () => ({ width: 640, height: 480, bits: 32 }));
    new ConsoleResizeCoordinator({ ...t.deps, rpc, askApproval }).request(900, 700, true);
    await flush();
    expect(rpc.mock.calls).toEqual([[4, 0, 900, 700], [2, 1, 640, 480]]);
    expect(t.fail).not.toHaveBeenCalled();
  });
  it("unchanged feedback has a positive status witness", async () => {
    const t = setup(); t.rpc.mockResolvedValue(state("unchanged"));
    const unchanged = vi.fn();
    new ConsoleResizeCoordinator({ ...t.deps, unchanged }).request(900, 700);
    await flush();expect(unchanged).toHaveBeenCalledWith(state("unchanged"));
  });
  it("refuses malformed, duplicated or oversized published alternatives", () => {
    for (const choices of [[{ width: 832, height: 624, bits: "32" }],
      [{ width: 300, height: 624, bits: 32 }], Array(33).fill({ width: 832, height: 624, bits: 32 }),
      Array(2).fill({ width: 832, height: 624, bits: 32 })]) {
      expect(() => parseDisplayResizeState(JSON.stringify({ ...state("ready"), choices }))).toThrow();
    }
  });
});


describe("selection reply recovery", () => {
  it("recovers a lost Keep Current reply without claiming a failed change", async () => {
    const t=setup();
    const rpc=vi.fn(async (action:number) => {
      if(action===2) throw new Error("lost reply");
      return state(action===4?"ready":"unchanged");
    });
    const askApproval=vi.fn(async()=>({width:640,height:480,bits:32}));
    new ConsoleResizeCoordinator({...t.deps,rpc,askApproval}).request(900,700,true);
    await flush();
    expect(rpc.mock.calls.map(([a])=>a)).toEqual([4,2,0]);
    expect(t.updates).toContainEqual(expect.objectContaining({phase:"queued",targetWidth:640,targetHeight:480}));
    expect(t.fail).toHaveBeenCalledTimes(1); // The connection error, never a false failed-change verdict.
    expect(t.updates[t.updates.length-1]).toBeNull();
  });
  it("requires the proposed target to exist in a published ready choice list", () => {
    for(const extra of [{allChoices:true,choices:[]},{allChoices:true},
      {choices:[{width:640,height:480,bits:32}]}]) {
      expect(()=>parseDisplayResizeState(JSON.stringify({...state("ready"),...extra}))).toThrow();
    }
  });
});
