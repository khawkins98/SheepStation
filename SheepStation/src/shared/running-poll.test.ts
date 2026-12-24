import { describe, expect, it } from "vitest";
import libraryActionsTs from "../library/library-actions.ts?raw";
import { RunningPoller } from "./running-poll.ts";

const VM = "mac-1.sheepvm";

// A window exactly as main.ts wires it: the poller's effects mutate the window's running set and
// record what the window did. `backend` is what get_running_vms answers; `null` is an IPC failure.
function windowUnderTest(initialRunning: string[] = []) {
  let running = new Set(initialRunning);
  const admissionTimeouts = new Set<string>([VM]);   // a refusal left over from an earlier start
  const log: string[] = [];
  let backend: Set<string> | null = new Set(initialRunning);
  let gate: Promise<void> | null = null;
  const poller = new RunningPoller({
    query: async () => { if (gate) await gate; return backend === null ? null : new Set(backend); },
    current: () => running,
    effects: {
      started: (id) => { admissionTimeouts.delete(id); log.push(`started ${id}`); },
      stopped: async (id) => { log.push(`asked why ${id} stopped`); log.push(`emit ${id} running=false`); },
      changed: async (next) => { running = next; log.push(`render ${[...next].join(",") || "none"}`); },
    },
  });
  const handlers = new Map<string, (event: { payload: unknown }) => void>();
  const listen = async (event: string, handler: (event: { payload: unknown }) => void) => {
    handlers.set(event, handler);
    return () => handlers.delete(event);
  };
  return {
    poller, log, admissionTimeouts, listen, handlers,
    running: () => running,
    setBackend(ids: string[] | null) { backend = ids === null ? null : new Set(ids); },
    hold() { let release!: () => void; gate = new Promise((r) => { release = r; }); return () => { gate = null; release(); }; },
    libraryStarts(id = VM) { handlers.get("vm-running-state")?.({ payload: { id, running: true } }); },
  };
}

describe("Console running status (#3689)", () => {
  it("sees a start that ended between two polls and asks why it stopped", async () => {
    const win = windowUnderTest();
    win.poller.noteStartReport({ id: VM, running: true }, VM);
    win.setBackend([]);            // the launcher already exited (ENOTDIR)
    await win.poller.poll();
    expect(win.log).toEqual([`asked why ${VM} stopped`, `emit ${VM} running=false`, "render none"]);
  });

  it("without a start report the stop is never seen", async () => {
    const win = windowUnderTest();
    win.setBackend([]);
    await win.poller.poll();
    expect(win.log).toEqual([]);
  });

  it("a healthy start renders running and clears the old refusal", async () => {
    const win = windowUnderTest();
    win.poller.noteStartReport({ id: VM, running: true }, VM);
    expect(win.running().has(VM)).toBe(false);   // a report never edits the authoritative set
    win.setBackend([VM]);
    await win.poller.poll();
    expect(win.log).toEqual([`started ${VM}`, `render ${VM}`]);
    expect(win.admissionTimeouts.has(VM)).toBe(false);
    expect(win.poller.pendingReports()).toEqual([]);
  });

  it("a report landing during an in-flight poll cannot turn that poll into a false stop", async () => {
    const win = windowUnderTest();
    win.setBackend([]);            // the backend answered before the launch
    const release = win.hold();
    const inFlight = win.poller.poll();
    win.poller.noteStartReport({ id: VM, running: true }, VM);
    release();
    await inFlight;
    expect(win.log).toEqual([]);   // no stop, no running=false for a live Mac
    expect(win.poller.pendingReports()).toEqual([VM]);
    win.setBackend([VM]);          // the next poll sees it running: one healthy start
    await win.poller.poll();
    expect(win.log).toEqual([`started ${VM}`, `render ${VM}`]);
  });

  it("is idempotent with a poll that already saw the Mac running", async () => {
    const win = windowUnderTest([VM]);
    win.poller.noteStartReport({ id: VM, running: true }, VM);
    await win.poller.poll();       // still running: nothing to do
    expect(win.log).toEqual([]);
    win.setBackend([]);
    await win.poller.poll();
    expect(win.log).toEqual([`asked why ${VM} stopped`, `emit ${VM} running=false`, "render none"]);
  });

  it("a failed backend query changes nothing and keeps the report", async () => {
    const win = windowUnderTest();
    win.poller.noteStartReport({ id: VM, running: true }, VM);
    win.setBackend(null);
    expect(await win.poller.poll()).toBeNull();
    expect(win.log).toEqual([]);
    expect(win.poller.pendingReports()).toEqual([VM]);
  });

  it("ignores stop reports, other Macs and malformed payloads", async () => {
    const win = windowUnderTest();
    for (const payload of [{ id: VM, running: false }, { id: "other.sheepvm", running: true }, null, { id: VM, running: "yes" }]) {
      win.poller.noteStartReport(payload, VM);
    }
    expect(win.poller.pendingReports()).toEqual([]);
  });

  it("library-actions.ts wires the Library's Start and the poll through this module", () => {
    expect(libraryActionsTs).toContain("const polled = await runningPoller.poll();");
    expect(libraryActionsTs).toContain('emit("vm-running-state", { id, running: true })');
  });
});
