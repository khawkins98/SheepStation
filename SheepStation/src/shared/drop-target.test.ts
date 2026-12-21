/**
 * Covers the bug a code review caught: `chooseDropTargetVm` must honor a selected VM even when it
 * is stopped, because `insert_runtime_optical` and the picker on that same detail pane both do. The
 * earlier inline version gated the selection on `runningVmIds.has(selectedVmId)`, so dropping a file
 * onto a stopped Mac's own detail pane silently missed it -- and, worse, could silently land on some
 * other, invisible running VM instead.
 */
import { describe, expect, it } from "vitest";
import { chooseDropTargetVm } from "./drop-target.ts";

const vms = [{ id: "a" }, { id: "b" }, { id: "c" }];

describe("chooseDropTargetVm", () => {
  it("targets the selected VM when it is running", () => {
    expect(
      chooseDropTargetVm({ vms, runningVmIds: new Set(["a"]), selectedVmId: "a" }),
    ).toEqual({ kind: "vm", id: "a" });
  });

  it("targets the selected VM even when it is stopped (the bug)", () => {
    // The detail pane for a stopped Mac is exactly what the user is looking at when they drop --
    // that must win regardless of whether some OTHER VM happens to be running.
    expect(
      chooseDropTargetVm({ vms, runningVmIds: new Set(["b"]), selectedVmId: "a" }),
    ).toEqual({ kind: "vm", id: "a" });
  });

  it("refuses a filtered drop without a visible selection even if one Mac is running", () => {
    expect(chooseDropTargetVm({
      vms, runningVmIds: new Set(["b"]), selectedVmId: null, filtered: true,
    })).toEqual({ kind: "refuse", reason: "filtered" });
  });

  it("targets the sole running VM when nothing is selected", () => {
    expect(
      chooseDropTargetVm({ vms, runningVmIds: new Set(["b"]), selectedVmId: null }),
    ).toEqual({ kind: "vm", id: "b" });
  });

  it("refuses ambiguously when nothing is selected and several VMs are running", () => {
    expect(
      chooseDropTargetVm({ vms, runningVmIds: new Set(["a", "b"]), selectedVmId: null }),
    ).toEqual({ kind: "refuse", reason: "ambiguous" });
  });

  it("refuses when nothing is selected and nothing is running", () => {
    expect(
      chooseDropTargetVm({ vms, runningVmIds: new Set(), selectedVmId: null }),
    ).toEqual({ kind: "refuse", reason: "none-running" });
  });

  it("ignores a selectedVmId that no longer names an existing VM", () => {
    // e.g. the VM was just deleted; fall through to running-count disambiguation rather than
    // targeting a dangling id.
    expect(
      chooseDropTargetVm({ vms, runningVmIds: new Set(["b"]), selectedVmId: "deleted" }),
    ).toEqual({ kind: "vm", id: "b" });
  });
});
