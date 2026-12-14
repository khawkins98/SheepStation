import { afterEach, expect, it, vi } from "vitest";
import { nextLaunch, unclassicSettings, type UnclassicStatus } from "./unclassic.ts";

const ready: UnclassicStatus = {
  connection: "enabled", ready: true, busy: false, problem: null, path: "/library",
};

afterEach(() => { vi.useRealTimers(); });

it("refreshes on open, skips redundant renders and stops polling after shutdown", async () => {
  vi.useFakeTimers();
  const busy = { ...ready, busy: true };
  const request = vi.fn().mockResolvedValue(busy);
  const render = vi.fn();
  const ui = unclassicSettings(request, render);
  await ui.run("open");
  expect(request.mock.calls).toEqual([["open"], ["status"]]);
  render.mockClear();
  await vi.advanceTimersByTimeAsync(2000);
  expect(render).not.toHaveBeenCalled();
  request.mockResolvedValue(ready);
  await vi.advanceTimersByTimeAsync(8000);
  expect(request).toHaveBeenCalledTimes(4);
  expect(render).toHaveBeenCalledTimes(1);
  expect(ui.view.status).toEqual(ready);
});

it("does not let a late focus read undo a disconnect or launch twice during a request", async () => {
  const request = vi.fn();
  let resolve!: (value: UnclassicStatus) => void;
  request.mockReturnValueOnce(new Promise<UnclassicStatus>((done) => { resolve = done; }));
  request.mockResolvedValue({ ...ready, connection: "absent" });
  const ui = unclassicSettings(request, vi.fn());
  const old = ui.run();
  const disconnect = ui.run("uninstall");
  await ui.run("open");
  await disconnect;
  resolve(ready);
  await old;
  expect(request.mock.calls).toEqual([["status"], ["uninstall"]]);
  expect(ui.view.status?.connection).toBe("absent");
});

it("keeps the previous state on refusal and permits a retry", async () => {
  const request = vi.fn().mockResolvedValue(ready);
  const ui = unclassicSettings(request, vi.fn());
  await ui.run();
  request.mockRejectedValueOnce("Library in use");
  await ui.run("open");
  expect(ui.view).toEqual({ status: ready, pending: null, error: "Library in use" });
  await ui.run();
  expect(ui.view.error).toBeNull();
});

it("never opens automatically during setup or re-enabling", async () => {
  vi.useFakeTimers({ toFake: ["performance"] });
  const request = vi.fn()
    .mockResolvedValue(ready)
    .mockResolvedValueOnce(ready)
    .mockResolvedValueOnce({ ...ready, connection: "disabled" })
    .mockResolvedValueOnce(ready);
  const ui = unclassicSettings(request, vi.fn());
  await ui.run("setup");
  await ui.run("open");
  expect(ui.view.status?.connection).toBe("enabled");
  await ui.run("disable");
  expect(ui.view.status?.connection).toBe("disabled");
  await ui.run("enable");
  await ui.run("open");
  expect(ui.view.status?.connection).toBe("enabled");
  expect(request.mock.calls).toEqual([["setup"], ["disable"], ["enable"]]);
  vi.advanceTimersByTime(600);
  await ui.run("open");
  expect(request.mock.calls.slice(-2)).toEqual([["open"], ["status"]]);
});

it("renders expanded workspace app counts when expanded is true", () => {
  expect(nextLaunch(3)).toBe("Firefox, Calculator and 5 built-in apps");
  expect(nextLaunch(3, true)).toBe("Firefox, Calculator and 7 built-in apps");
  expect(nextLaunch(0, true)).toBe("7 built-in apps only");
});
