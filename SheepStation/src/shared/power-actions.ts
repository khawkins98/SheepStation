/**
 * Which power verbs a Mac offers, and what they are called.
 *
 * One list for the Mac actions menu. The Library once decided independently
 * and drifted: its header offered New World Macs only "Force Stop"
 * while the Console's power panel offered the same Macs a clean "Shut Down". That was never a
 * capability difference -- `request_guest_shutdown` is not gated by generation -- so the newer,
 * better-supported machine simply appeared to have lost the safe option.
 *
 * The clean path is `stop`; host termination is `force-stop` and is always marked destructive.
 * See the IA spec, section 3.7.
 */
export interface PowerAction {
  /** The `data-action` the button carries. */
  action: "launch" | "sleep" | "wake" | "restart" | "stop" | "force-stop";
  label: string;
  /** Destructive verbs are styled as such and are never the default. */
  danger: boolean;
}

/**
 * Only managed New World Macs outside New Classic restart in-process on `SIGHUP` / CUDA RESET
 * (`MachineProfileIsNewWorld()` in `main_unix.cpp`); Old World and New Classic stop cleanly.
 */
export function canRestartMac(
  vm: { machine_target: string; system_architecture?: string | null },
): boolean {
  return vm.machine_target === "newworld" && vm.system_architecture !== "newclassic";
}

/**
 * `Shut Down` and `Force Stop` are identical across generations; `Restart` is added only where
 * in-process Restart is supported.
 */
export function powerActions(
  vm: { machine_target: string; system_architecture?: string | null },
  isRunning: boolean,
  isSleeping = false,
): PowerAction[] {
  if (!isRunning) {
    return [{ action: "launch", label: "Start", danger: false }];
  }
  return [
    {
      action: isSleeping ? "wake" : "sleep",
      label: isSleeping ? "Wake" : "Sleep",
      danger: false,
    },
    { action: "stop", label: "Shut Down", danger: false },
    ...(canRestartMac(vm) ? [{ action: "restart" as const, label: "Restart", danger: false }] : []),
    { action: "force-stop", label: "Force Stop", danger: true },
  ];
}

/** The shared safe-stop verb for a compact presentation. */
export function primaryStopLabel(vm: { machine_target: string; system_architecture?: string | null }): string {
  const stop = powerActions(vm, true).find((a) => a.action === "stop");
  return stop ? stop.label : "Shut Down";
}
