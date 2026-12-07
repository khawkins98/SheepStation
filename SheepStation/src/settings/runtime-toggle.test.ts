import { describe, expect, it, vi } from "vitest";
import {
  applyRuntimeInputLockoutToggle,
  bindRuntimeToggles,
  type RuntimeToggleElement,
} from "./runtime-toggle.ts";

interface FakeToggle extends RuntimeToggleElement {
  dispatchChange: () => void;
}

function makeFakeToggle(initialValue: string, rkey = "input_lockout"): FakeToggle {
  const listeners: Array<() => void> = [];
  return {
    value: initialValue,
    dataset: { rkey },
    addEventListener(type, listener) {
      if (type === "change") listeners.push(listener);
    },
    dispatchChange() {
      for (const listener of listeners) listener();
    },
  };
}

async function flushMicrotasks(): Promise<void> {
  await Promise.resolve();
  await Promise.resolve();
}

describe("applyRuntimeInputLockoutToggle", () => {
  it("invokes rpc_set_input_lockout directly when running and reports instant change", async () => {
    const invoke = vi.fn(async () => undefined);
    const showToast = vi.fn();
    const onRevert = vi.fn();

    const okOn = await applyRuntimeInputLockoutToggle({
      vmId: "mac-1.sheepvm",
      isRunning: true,
      enabled: true,
      invoke,
      showToast,
      onRevert,
    });
    expect(okOn).toBe(true);
    expect(invoke).toHaveBeenCalledTimes(1);
    expect(invoke).toHaveBeenCalledWith("rpc_set_input_lockout", {
      id: "mac-1.sheepvm",
      enabled: true,
    });
    expect(showToast).toHaveBeenCalledWith("Input lockout enabled — instant", "info", 2000);
    expect(onRevert).not.toHaveBeenCalled();

    invoke.mockClear();
    showToast.mockClear();

    const okOff = await applyRuntimeInputLockoutToggle({
      vmId: "mac-1.sheepvm",
      isRunning: true,
      enabled: false,
      invoke,
      showToast,
      onRevert,
    });
    expect(okOff).toBe(true);
    expect(invoke).toHaveBeenCalledTimes(1);
    expect(invoke).toHaveBeenCalledWith("rpc_set_input_lockout", {
      id: "mac-1.sheepvm",
      enabled: false,
    });
    expect(showToast).toHaveBeenCalledWith("Input lockout disabled — instant", "info", 2000);
    expect(onRevert).not.toHaveBeenCalled();
  });

  it("reports RPC failure honestly without calling set_runtime_control and invokes onRevert", async () => {
    const invoke = vi.fn(async () => {
      throw new Error("RPC not available yet: Connection refused");
    });
    const showToast = vi.fn();
    const onRevert = vi.fn();

    const ok = await applyRuntimeInputLockoutToggle({
      vmId: "mac-1.sheepvm",
      isRunning: true,
      enabled: true,
      invoke,
      showToast,
      onRevert,
    });

    expect(ok).toBe(false);
    expect(invoke).toHaveBeenCalledTimes(1);
    expect(invoke).toHaveBeenCalledWith("rpc_set_input_lockout", {
      id: "mac-1.sheepvm",
      enabled: true,
    });
    expect(invoke).not.toHaveBeenCalledWith("set_runtime_control", expect.anything());
    expect(onRevert).toHaveBeenCalledTimes(1);
    expect(showToast).toHaveBeenCalledTimes(1);
    expect(showToast).toHaveBeenCalledWith(
      "Could not toggle input lockout: Error: RPC not available yet: Connection refused",
      "error",
    );
  });

  it("does not invoke RPC when stopped so next-start settings stay editable", async () => {
    const invoke = vi.fn();
    const showToast = vi.fn();
    const onRevert = vi.fn();

    const ok = await applyRuntimeInputLockoutToggle({
      vmId: "mac-1.sheepvm",
      isRunning: false,
      enabled: true,
      invoke,
      showToast,
      onRevert,
    });

    expect(ok).toBe(true);
    expect(invoke).not.toHaveBeenCalled();
    expect(onRevert).not.toHaveBeenCalled();
    expect(showToast).toHaveBeenCalledWith("Input lockout enabled for next start", "info", 2500);
  });
});

describe("bindRuntimeToggles", () => {
  it("tracks committed state across success and failure and reverts both UI and storage on RPC error", async () => {
    const toggle = makeFakeToggle("");
    const invoke = vi.fn<(...args: unknown[]) => Promise<unknown>>();
    const showToast = vi.fn();
    const onRevertInputLockout = vi.fn();

    bindRuntimeToggles([toggle], {
      getSelectedVmId: () => "mac-1.sheepvm",
      isRunning: () => true,
      invoke,
      showToast,
      onRevertInputLockout,
    });

    // 1. Toggle Off -> On succeeds via RPC: value stays "1".
    invoke.mockResolvedValueOnce(undefined);
    toggle.value = "1";
    toggle.dispatchChange();
    await flushMicrotasks();

    expect(toggle.value).toBe("1");
    expect(onRevertInputLockout).not.toHaveBeenCalled();
    expect(showToast).toHaveBeenCalledWith("Input lockout enabled — instant", "info", 2000);

    // 2. Toggle On -> Off fails via RPC: reverts to last committed "1" (not "") and shows error.
    invoke.mockRejectedValueOnce("Broken pipe");
    showToast.mockClear();
    toggle.value = "";
    toggle.dispatchChange();
    await flushMicrotasks();

    expect(toggle.value).toBe("1");
    expect(onRevertInputLockout).toHaveBeenCalledTimes(1);
    expect(onRevertInputLockout).toHaveBeenCalledWith("mac-1.sheepvm", "1");
    expect(showToast).toHaveBeenCalledWith("Could not toggle input lockout: Broken pipe", "error");
  });

  it("ignores changes when no Mac is selected or rkey is not input_lockout", async () => {
    const otherToggle = makeFakeToggle("1", "other_key");
    const lockoutToggle = makeFakeToggle("");
    const invoke = vi.fn();
    const showToast = vi.fn();

    bindRuntimeToggles([otherToggle, lockoutToggle], {
      getSelectedVmId: () => null,
      isRunning: () => true,
      invoke,
      showToast,
    });

    otherToggle.dispatchChange();
    lockoutToggle.value = "1";
    lockoutToggle.dispatchChange();
    await flushMicrotasks();

    expect(invoke).not.toHaveBeenCalled();
    expect(showToast).not.toHaveBeenCalled();
  });
});
