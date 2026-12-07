import { describe, expect, it } from "vitest";
import { RunningPoller } from "./running-poll.ts";
import { VdeLaunchNotice, type VdeLaunchReport } from "./vde-launch-notice.ts";

const error = "VDE Bridge could not connect. Start the switch.";

describe("Console VDE startup reports", () => {
  it("can show the first report after a reported Start exits before a running poll", async () => {
    const notice = new VdeLaunchNotice();
    const stops: string[] = [];
    const poller = new RunningPoller({
      query: async () => new Set<string>(),
      current: () => new Set<string>(),
      effects: {
        started() { throw new Error("this Mac was never observed running"); },
        async stopped(id) { stops.push(id); },
        async changed() {},
      },
    });
    poller.noteStartReport({ id: "mac", running: true }, "mac");
    notice.observe({ launchId: 7, detail: null });
    const status = await poller.poll();
    expect(stops).toEqual(["mac"]);
    expect(status?.running.has("mac")).toBe(false);
    // The Console requests the supervisor report after every poll, including
    // a stopped result. The stderr reader's report survives the reap.
    await Promise.resolve({ launchId: 7, detail: error }).then(report => notice.observe(report));
    expect(notice.visible).toEqual({ launchId: 7, detail: error });
  });

  it("ignores an old IPC reply after a same-Mac retry without waiting for a stop poll", async () => {
    const notice = new VdeLaunchNotice();
    notice.observe({ launchId: 10, detail: null });
    let reply!: (report: VdeLaunchReport) => void;
    const pending = new Promise<VdeLaunchReport>(resolve => { reply = resolve; })
      .then(report => notice.observe(report));

    // The fresh process event arrives while the first run's IPC is still in flight.
    notice.observe({ launchId: 11, detail: null });
    reply({ launchId: 10, detail: error });
    expect(await pending).toBe(false);
    expect(notice.visible).toBeNull();
  });

  it("scopes dismissal to a process launch and keeps it across same-PID Restart", () => {
    const notice = new VdeLaunchNotice();
    const report = { launchId: 12, detail: error };
    notice.observe(report);
    expect(notice.observe({ launchId: 12, detail: null })).toBe(false);
    expect(notice.visible).toEqual(report);
    expect(notice.dismiss(12)).toBe(true);

    // Same-PID Restart advances the guest run, with the original launch ID in
    // the VDE snapshot. An identical diagnostic from a fresh Start can show again.
    expect(notice.observe(report)).toBe(false);
    expect(notice.visible).toBeNull();
    notice.observe({ launchId: 14, detail: error });
    expect(notice.dismiss(12)).toBe(false);
    expect(notice.visible).toEqual({ launchId: 14, detail: error });
  });
});
