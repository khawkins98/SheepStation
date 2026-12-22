/**
 * Live runtime toggles (`[data-action='runtime-toggle']`) over C2.0 RPC.
 *
 * Technical: `input_lockout` toggles a running emulator immediately over UDS RPC
 * (`rpc_set_input_lockout`); the legacy `set_runtime_control` file-polling fallback is
 * retired, so there is no fallback path when RPC fails. Diagnostics controls remain editable
 * while a Mac is stopped (`next-start` availability), so stopped Macs persist the env value
 * via `captureDebugEnvVars()` without calling RPC.
 *
 * Plain terms: when the Mac is running, toggling Input Lockout applies live over RPC or
 * reverts the control and shows the error honestly; when stopped, it only saves for next Start.
 */

import { errorMessage } from "../shared/command-error.ts";

export type RuntimeToggleToastKind = "info" | "success" | "error";

export interface RuntimeToggleElement {
  value: string;
  dataset: { rkey?: string };
  addEventListener: (type: "change", listener: () => void) => void;
}

export interface RuntimeInputLockoutOptions {
  vmId: string;
  isRunning: boolean;
  enabled: boolean;
  invoke: (cmd: string, args: Record<string, unknown>) => Promise<unknown>;
  showToast: (message: string, type: RuntimeToggleToastKind, durationMs?: number) => void;
  onRevert?: () => void;
}

export interface RuntimeToggleBindings {
  getSelectedVmId: () => string | null;
  isRunning: (vmId: string) => boolean;
  invoke: (cmd: string, args: Record<string, unknown>) => Promise<unknown>;
  showToast: (message: string, type: RuntimeToggleToastKind, durationMs?: number) => void;
  onRevertInputLockout?: (vmId: string, previousValue: string) => void;
}

/**
 * Apply an `input_lockout` change from Settings → Diagnostics.
 *
 * Returns `true` when the caller may treat the new control value as committed (either RPC
 * succeeded while running, or the Mac is stopped so the env change applies on next Start).
 * Returns `false` when the live RPC call failed, after calling `onRevert()` and reporting
 * the failure honestly via `showToast(..., "error")`.
 */
export async function applyRuntimeInputLockoutToggle(
  options: RuntimeInputLockoutOptions,
): Promise<boolean> {
  const { vmId, isRunning, enabled, invoke, showToast, onRevert } = options;
  if (!isRunning) {
    showToast(
      `Input lockout ${enabled ? "enabled" : "disabled"} for next start`,
      "info",
      2500,
    );
    return true;
  }
  try {
    await invoke("rpc_set_input_lockout", { id: vmId, enabled });
    showToast(
      `Input lockout ${enabled ? "enabled" : "disabled"} — instant`,
      "info",
      2000,
    );
    return true;
  } catch (err) {
    onRevert?.();
    showToast(`Could not toggle input lockout: ${errorMessage(err)}`, "error");
    return false;
  }
}

/**
 * Wire `[data-action='runtime-toggle']` elements to C2.0 RPC with no `runtime_control` fallback.
 */
export function bindRuntimeToggles(
  elements: Iterable<RuntimeToggleElement>,
  bindings: RuntimeToggleBindings,
): void {
  for (const input of elements) {
    let committedValue = input.value;
    let activeSeq = 0;

    input.addEventListener("change", () => {
      const vmId = bindings.getSelectedVmId();
      if (!vmId) return;
      if (input.dataset.rkey !== "input_lockout") return;

      const previousValue = committedValue;
      const nextValue = input.value;
      const seq = ++activeSeq;

      void applyRuntimeInputLockoutToggle({
        vmId,
        isRunning: bindings.isRunning(vmId),
        enabled: nextValue === "1",
        invoke: bindings.invoke,
        showToast: bindings.showToast,
        onRevert: () => {
          if (seq !== activeSeq) return;
          input.value = previousValue;
          bindings.onRevertInputLockout?.(vmId, previousValue);
        },
      }).then((committed) => {
        if (committed && seq === activeSeq) {
          committedValue = nextValue;
        }
      });
    });
  }
}
