import { describe, expect, it, vi } from "vitest";
import { unclassicSettings, type UnclassicInstallProgress, type UnclassicRuntimeStatus } from "../settings/unclassic.ts";
import {
  attachUnclassicSettingsWindow,
  isUnclassicCloseBlocked,
  shouldSuppressUnclassicEnterRepeat,
} from "./unclassic-settings.ts";

const installedStatus: UnclassicRuntimeStatus = {
  available: true,
  managedInstalled: true,
  installerAvailable: true,
  version: "0.2.4",
  license: "GPL-2.0-or-later",
  licenseUrl: "https://www.gnu.org/licenses/old-licenses/gpl-2.0.html",
  sourceUrl: "https://github.com/khawkins98/SheepStation",
  installerBytes: 710_943_310,
  path: "/Users/demo/Library/Application Support/SheepStation/tools/unclassic",
  backendKrunAvailable: false,
};

function makeFakeTarget() {
  const listeners = new Map<string, Set<EventListener>>();
  return {
    addEventListener(type: string, listener: EventListener) {
      if (!listeners.has(type)) listeners.set(type, new Set());
      listeners.get(type)!.add(listener);
    },
    removeEventListener(type: string, listener: EventListener) {
      listeners.get(type)?.delete(listener);
    },
    dispatch(type: string, event: Record<string, unknown> = {}) {
      for (const listener of listeners.get(type) ?? []) {
        listener(event as unknown as Event);
      }
    },
    count(type: string) {
      return listeners.get(type)?.size ?? 0;
    },
  };
}

describe("shared UnClassic settings window controller", () => {
  it("suppresses auto-repeat Enter only on unclassic action targets", () => {
    expect(
      shouldSuppressUnclassicEnterRepeat({
        repeat: true,
        key: "Enter",
        target: { dataset: { action: "unclassic" } } as unknown as EventTarget,
      }),
    ).toBe(true);
    expect(
      shouldSuppressUnclassicEnterRepeat({
        repeat: false,
        key: "Enter",
        target: { dataset: { action: "unclassic" } } as unknown as EventTarget,
      }),
    ).toBe(false);
    expect(
      shouldSuppressUnclassicEnterRepeat({
        repeat: true,
        key: "Enter",
        target: { dataset: { action: "other" } } as unknown as EventTarget,
      }),
    ).toBe(false);
    expect(
      shouldSuppressUnclassicEnterRepeat({
        repeat: true,
        key: "Space",
        target: { dataset: { action: "unclassic" } } as unknown as EventTarget,
      }),
    ).toBe(false);
  });

  it("enforces pending-install close guard, Enter suppression, progress wiring, and clean disposal", async () => {
    let finishInstall!: (status: UnclassicRuntimeStatus) => void;
    const request = vi.fn().mockImplementation((action: string) => {
      if (action === "status") return Promise.resolve(installedStatus);
      return new Promise<UnclassicRuntimeStatus>((resolve) => {
        finishInstall = resolve;
      });
    });
    const render = vi.fn();
    const controller = unclassicSettings(request, render);
    const target = makeFakeTarget();

    const handlers = new Map<string, (event: { payload: unknown }) => void>();
    const unlistens: Array<ReturnType<typeof vi.fn>> = [];
    const listen = vi.fn().mockImplementation(async (event: string, handler: (e: { payload: unknown }) => void) => {
      handlers.set(event, handler);
      const unlisten = vi.fn();
      unlistens.push(unlisten);
      return unlisten;
    });
    const onStatusChange = vi.fn();
    const onCloseBlocked = vi.fn();

    const binding = attachUnclassicSettingsWindow({
      controller,
      listen,
      onStatusChange,
      onCloseBlocked,
      eventTarget: target,
    });

    await Promise.resolve();
    await Promise.resolve();
    expect(request).toHaveBeenCalledWith("status");
    expect(onStatusChange).toHaveBeenCalledWith(installedStatus);
    expect(binding.blockCloseIfPending()).toBe(false);
    expect(onCloseBlocked).not.toHaveBeenCalled();

    // Repeat Enter on unclassic button is prevented.
    const preventDefault = vi.fn();
    target.dispatch("keydown", {
      repeat: true,
      key: "Enter",
      target: { dataset: { action: "unclassic" } },
      preventDefault,
    });
    expect(preventDefault).toHaveBeenCalledTimes(1);

    // Pending install blocks closing the window and tracks progress events.
    const installPromise = controller.run("install");
    expect(isUnclassicCloseBlocked(controller.view)).toBe(true);
    expect(binding.blockCloseIfPending()).toBe(true);
    expect(onCloseBlocked).toHaveBeenCalledTimes(1);

    const progress: UnclassicInstallProgress = {
      phase: "downloading",
      downloadedBytes: 100,
      totalBytes: 200,
    };
    handlers.get("unclassic-runtime-progress")?.({ payload: progress });
    expect(controller.view.progress).toEqual(progress);

    finishInstall(installedStatus);
    await installPromise;
    expect(binding.blockCloseIfPending()).toBe(false);

    // unclassic-runtime-changed clears progress and refreshes status.
    handlers.get("unclassic-runtime-changed")?.({ payload: undefined });
    await Promise.resolve();
    await Promise.resolve();
    expect(request).toHaveBeenCalledWith("status");

    // Focus and vm-running-state trigger status refresh.
    const callsBeforeFocus = request.mock.calls.length;
    target.dispatch("focus");
    expect(request.mock.calls.length).toBe(callsBeforeFocus + 1);
    handlers.get("vm-running-state")?.({ payload: { id: "m1", running: true } });
    expect(request.mock.calls.length).toBe(callsBeforeFocus + 2);

    // Dispose tears down both DOM and Tauri listeners cleanly.
    binding.dispose();
    expect(target.count("focus")).toBe(0);
    expect(target.count("keydown")).toBe(0);
    for (const unlisten of unlistens) {
      expect(unlisten).toHaveBeenCalledTimes(1);
    }
  });

  it("unlistens Tauri handlers that resolve after dispose", async () => {
    const controller = unclassicSettings(vi.fn().mockResolvedValue(installedStatus), vi.fn());
    const target = makeFakeTarget();
    const lateUnlisten = vi.fn();
    let resolveListen!: (fn: () => void) => void;
    const listen = vi.fn().mockImplementation(
      () => new Promise<() => void>((resolve) => { resolveListen = resolve; }),
    );

    const binding = attachUnclassicSettingsWindow({
      controller,
      listen,
      eventTarget: target,
    });
    binding.dispose();
    resolveListen(lateUnlisten);
    await Promise.resolve();
    await Promise.resolve();
    expect(lateUnlisten).toHaveBeenCalledTimes(1);
  });
});
