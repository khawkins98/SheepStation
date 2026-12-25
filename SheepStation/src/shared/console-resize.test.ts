import { describe, expect, it, vi } from "vitest";
import { ConsoleResizeCoordinator, ConsoleResizeSessions, mayRequestDisplayResize, parseDisplayResizeState, type DisplayResizeState } from "./console-resize.ts";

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

describe("resolution approval ownership across same-PID Restart", () => {
  it("dismisses the old approval, refuses its late Yes, and requires fresh Browse consent", async () => {
    const sessions = new ConsoleResizeSessions();
    const old = setup();
    let oldSignal: AbortSignal | undefined;
    let oldYes: ((yes: boolean) => void) | undefined;
    // Retain a deliberately late promise: disposal must refuse even a UI which
    // reports Yes after its abort notification. The real modal resolves false.
    old.askApproval.mockImplementation((_plan, signal) => new Promise<boolean>((resolve) => {
      oldSignal = signal; oldYes = resolve;
    }));
    const owner = sessions.forRun("mac", sessions.beginRequest("mac"), 10, () =>
      new ConsoleResizeCoordinator({ ...old.deps, current: () => sessions.isCurrent("mac", 10) }))!;
    owner.request(900, 700); await flush();
    expect(oldSignal?.aborted).toBe(false);
    sessions.restarted({ id: "mac", runId: 11 }, 11);
    expect(oldSignal?.aborted).toBe(true);
    expect(sessions.get("mac")).toBeUndefined();
    oldYes!(true); await flush();
    expect(old.rpc.mock.calls.some(([action]) => action === 2)).toBe(false);

    const fresh = setup();
    fresh.rpc.mockImplementation(async (action) => state(action === 4 ? "ready" : action === 2 ? "queued" : "complete", 2));
    const next = sessions.forRun("mac", sessions.beginRequest("mac"), 11, () =>
      new ConsoleResizeCoordinator({ ...fresh.deps, current: () => sessions.isCurrent("mac", 11) }))!;
    next.request(1100, 800, true); await flush();
    expect(fresh.askApproval).toHaveBeenCalledTimes(1);
    expect(fresh.rpc.mock.calls.map(([action]) => action)).toEqual([4, 2, 0]);
    expect(fresh.fail).not.toHaveBeenCalled();
  });

  it("uses the modal abort contract to settle a pending approval as Cancel", async () => {
    const sessions = new ConsoleResizeSessions();
    const t = setup();
    let dismissed = false;
    t.askApproval.mockImplementation((_plan, signal) => new Promise<boolean>((resolve) => {
      signal.addEventListener("abort", () => { dismissed = true; resolve(false); }, { once: true });
    }));
    const controller = sessions.forRun("mac", sessions.beginRequest("mac"), 10, () => new ConsoleResizeCoordinator(t.deps))!;
    controller.request(900, 700); await flush();
    sessions.restarted({ id: "mac", runId: 11 }, 11); await flush();
    expect(dismissed).toBe(true);
    expect(t.rpc.mock.calls.some(([action]) => action === 2)).toBe(false);
  });

  it("leaves foreign, stale, malformed, missing-owner and duplicate events harmless", async () => {
    const sessions = new ConsoleResizeSessions();
    const t = setup();
    let signal: AbortSignal | undefined;
    let yes: ((yes: boolean) => void) | undefined;
    t.askApproval.mockImplementation((_plan, s) => new Promise<boolean>((resolve) => { signal = s; yes = resolve; }));
    const controller = sessions.forRun("mac", sessions.beginRequest("mac"), 12, () => new ConsoleResizeCoordinator(t.deps))!;
    controller.request(900, 700); await flush();
    for (const [payload, current] of [
      [{ id: "other", runId: 13 }, 13],
      [{ id: "mac", runId: 11 }, 12],
      [{ id: "mac", runId: 11 }, 11], // Older snapshot cannot invalidate an already-newer owner.
      [{ id: "mac", runId: 13 }, undefined],
      [{ id: "mac", runId: NaN }, NaN],
      [{ id: "mac", runId: 12 }, 12], // Delayed/duplicate event for this very run.
      [undefined, 13],
    ] as const) sessions.restarted(payload, current);
    expect(signal?.aborted).toBe(false);
    expect(sessions.get("mac")).toBe(controller);
    yes!(true); await flush();
    expect(t.rpc.mock.calls.filter(([action]) => action === 2)).toHaveLength(1);
  });

  it("refuses an old creation snapshot after restart and keeps the latest pending request", () => {
    const sessions = new ConsoleResizeSessions();
    const create = vi.fn(() => new ConsoleResizeCoordinator(setup().deps));
    const oldToken = sessions.beginRequest("mac");
    sessions.restarted({ id: "mac", runId: 11 }, 11);
    expect(sessions.forRun("mac", oldToken, 10, create)).toBeNull();
    const currentToken = sessions.beginRequest("mac");
    expect(sessions.forRun("mac", oldToken, 11, create)).toBeNull();
    expect(sessions.forRun("mac", currentToken, 11, create)).not.toBeNull();
    expect(create).toHaveBeenCalledTimes(1);
    const pending = sessions.beginRequest("mac");
    sessions.clear("mac");
    expect(sessions.forRun("mac", pending, 11, create)).toBeNull();
    expect(create).toHaveBeenCalledTimes(1);
  });
});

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

describe("native resize echoes", () => {
  it("preserves Browse through duplicate approval and cancellation echoes", async () => {
    const t = setup();
    const owner = new ConsoleResizeCoordinator({ ...t.deps,
      askApproval: async (_, signal) => {
        owner.request(900, 700);
        expect(signal.aborted).toBe(false);
        return "browse" as const;
      },
    });
    t.rpc.mockImplementation(async action => {
      if (action === 3) owner.request(900, 700);
      return state(action === 1 ? "ready" : "unchanged");
    });
    owner.request(900, 700);
    await flush();
    expect(t.rpc.mock.calls.map(([action]) => action)).toEqual([1, 3, 4]);
    expect(t.fail).not.toHaveBeenCalled();
  });

  it("retains the last A in A to B to A and permits a later retry", async () => {
    const t = setup(false);
    const owner = new ConsoleResizeCoordinator(t.deps);
    owner.request(900, 700);
    owner.request(950, 710);
    owner.request(900, 700);
    await flush();
    owner.request(900, 700);
    await flush();
    expect(t.rpc.mock.calls.filter(([action]) => action === 1).map(call => call[2]))
      .toEqual([900, 900, 900]);
    expect(t.askApproval).toHaveBeenCalledTimes(2);
  });
});
