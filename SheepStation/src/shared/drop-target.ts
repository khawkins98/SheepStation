/**
 * Which VM a file dropped on the library window should target.
 *
 * A drop on a Console window is unambiguous (that window IS one VM) and does not go through this
 * function. A drop on the library window names no VM by itself -- UNLESS a VM's detail pane is the
 * thing on screen (`selectedVmId`), which is as strong a "this window" signal as a Console window's
 * own vmId, running or not: `insert_runtime_optical` supports a stopped VM (main.rs's `None` RPC
 * branch), and the picker on that same detail pane already targets it regardless of running state.
 * So a selected VM wins outright, with no running-state gate on the selection itself.
 *
 * Absent a selection, guessing among several running Macs would insert into the wrong emulator
 * silently, so that case is a refusal, not a guess.
 */
export type DropTarget =
  | { kind: "vm"; id: string }
  | { kind: "refuse"; reason: "none-running" | "ambiguous" | "filtered" };

export function chooseDropTargetVm(args: {
  vms: ReadonlyArray<{ id: string }>;
  runningVmIds: ReadonlySet<string>;
  selectedVmId: string | null;
  filtered?: boolean;
}): DropTarget {
  const { vms, runningVmIds, selectedVmId } = args;

  if (selectedVmId && vms.some((vm) => vm.id === selectedVmId)) {
    return { kind: "vm", id: selectedVmId };
  }

  // A search with no matching selection never implies consent to use a running Mac.
  if (args.filtered) return { kind: "refuse", reason: "filtered" };
  const running = vms.filter((vm) => runningVmIds.has(vm.id));
  if (running.length === 0) return { kind: "refuse", reason: "none-running" };
  if (running.length > 1) return { kind: "refuse", reason: "ambiguous" };
  return { kind: "vm", id: running[0].id };
}
