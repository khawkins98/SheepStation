import { describe, expect, it, vi } from "vitest";
import { unclassicSettings, type UnclassicRuntimeStatus } from "./unclassic.ts";

const installed: UnclassicRuntimeStatus = {
  available: true,
  managedInstalled: true,
  installerAvailable: true,
  version: "0.2.0",
  license: "GPL-2.0-or-later",
  licenseUrl: "https://www.gnu.org/licenses/old-licenses/gpl-2.0.html",
  sourceUrl: "https://github.com/khawkins98/SheepStation",
  installerBytes: 512 * 1024 * 1024,
  path: "/Users/demo/Library/Application Support/SheepStation/tools/unclassic",
  backendKrunAvailable: false,
};

const notInstalled: UnclassicRuntimeStatus = {
  ...installed,
  available: false,
  managedInstalled: false,
};

describe("unclassicSettings controller", () => {
  it("loads runtime status, skips redundant renders, and updates after install/remove", async () => {
    const request = vi.fn().mockResolvedValue(notInstalled);
    const render = vi.fn();
    const ui = unclassicSettings(request, render);

    await ui.run("status");
    expect(render).toHaveBeenCalledTimes(1);
    render.mockClear();

    await ui.run("status");
    expect(render).not.toHaveBeenCalled();

    request.mockResolvedValueOnce(installed);
    await ui.run("install");
    expect(ui.view.status).toEqual(installed);
    expect(ui.view.pending).toBeNull();
    expect(render).toHaveBeenCalledTimes(2);
  });

  it("ignores stale focus reads that resolve after an install or removal", async () => {
    const request = vi.fn();
    let resolveStatus!: (value: UnclassicRuntimeStatus) => void;
    request.mockReturnValueOnce(new Promise<UnclassicRuntimeStatus>((done) => {
      resolveStatus = done;
    }));
    request.mockResolvedValueOnce(notInstalled);

    const ui = unclassicSettings(request, vi.fn());
    const focusRead = ui.run("status");
    const removal = ui.run("remove");
    await ui.run("install"); // ignored while remove is pending
    await removal;
    resolveStatus(installed);
    await focusRead;

    expect(request.mock.calls).toEqual([["status"], ["remove"]]);
    expect(ui.view.status?.managedInstalled).toBe(false);
  });

  it("retains the last known status on error and clears error on retry", async () => {
    const request = vi.fn().mockResolvedValue(installed);
    const ui = unclassicSettings(request, vi.fn());
    await ui.run();

    request.mockRejectedValueOnce("SHA-256 verification failed");
    await ui.run("install");
    expect(ui.view).toEqual({
      status: installed,
      pending: null,
      error: "SHA-256 verification failed",
    });

    await ui.run("status");
    expect(ui.view.error).toBeNull();
    expect(ui.view.status).toEqual(installed);
  });
});
