import { beforeAll, describe, expect, it, vi } from "vitest";
import { renderUnclassic, unclassicSettings, type UnclassicRuntimeStatus } from "./unclassic.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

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

it("explains recovery before removal or repair", () => {
  for (const status of [installed, notInstalled]) {
    const html = renderUnclassic({ status, pending: null, error: null });
    expect(html).toContain("UnClassic Recovery");
    expect(html).toContain("starts fresh");
  }
});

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

  it("tracks download percentage, verifying, and extracting progress bars during install", async () => {
    let finishInstall!: (value: UnclassicRuntimeStatus) => void;
    const request = vi.fn().mockImplementation((action: string) => {
      if (action === "status") return Promise.resolve(notInstalled);
      return new Promise<UnclassicRuntimeStatus>((resolve) => {
        finishInstall = resolve;
      });
    });
    const render = vi.fn();
    const ui = unclassicSettings(request, render);
    await ui.run("status");

    const pendingInstall = ui.run("install");
    expect(renderUnclassic(ui.view)).toContain('<progress class="unclassic-progress"');

    ui.setProgress({ phase: "downloading", downloadedBytes: 250_000_000, totalBytes: 500_000_000 });
    const dlHtml = renderUnclassic(ui.view);
    expect(dlHtml).toContain('<progress class="unclassic-progress" max="100" value="50"');
    expect(dlHtml).toContain("(50%)");

    ui.setProgress({ phase: "verifying", downloadedBytes: 500_000_000, totalBytes: 500_000_000 });
    expect(renderUnclassic(ui.view)).toContain("Verifying SHA-256 checksum");

    ui.setProgress({ phase: "extracting", downloadedBytes: 500_000_000, totalBytes: 500_000_000 });
    expect(renderUnclassic(ui.view)).toContain("Extracting Linux runtime");

    finishInstall(installed);
    await pendingInstall;
    expect(ui.view.pending).toBeNull();
    expect(ui.view.progress).toBeUndefined();
    expect(renderUnclassic(ui.view)).not.toContain("<progress");
  });

  it("disables Remove Linux Runtime… and shows guidance while an UnClassic Mac is running", () => {
    const html = renderUnclassic({
      status: { ...installed, activeUnclassicMac: true },
      pending: null,
      error: null,
    });
    expect(html).toContain("Remove Linux Runtime…");
    expect(html).toMatch(/data-unclassic="remove"\s+aria-disabled="true" disabled/);
    expect(html).toContain("Shut down running UnClassic Macs before removing the Linux runtime.");
  });
});
