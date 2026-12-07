/**
 * Guest Virtual Memory receipt check for packaged-WebView boot logs (#1897, #3451, #3675).
 *
 * WHY (technical): since #3451 (maintainer decision 2026-11-28) an unset NS_M18_GUEST_VM_OFF
 * resolves to `policy=guest-controlled` on the supported scope (NewWorld, exact v02.28, Coherent,
 * 128/256/512 MiB) and `[ARCHITECTURE] ... vm=on` follows from it; a fresh 9.2.2 install has VM
 * on in its Memory control panel. The specs used to pin the pre-#3451 hybrid `vm=off`, so they
 * failed on a product doing exactly what the policy says (#3675).
 *
 * WHY (plain): a spec must not pass by matching the wrong VM state's receipt, and must not fail
 * because the default changed. It checks that the receipts agree with each other instead.
 *
 * This is a line-for-line port of `policyFailures` from SheepShaver/e2e/sse2e/vm_policy.py
 * (`policy_failures`), so the WebView lanes and the Python lanes apply one rule. Change both
 * together. What it does NOT establish: that VM-on is healthy on a medium (the lane's own
 * outcome witnesses and DSErr do that), or which policy a binary that printed no policy receipt
 * would have picked (that fails closed here).
 */

export const GUEST_CONTROLLED = "guest-controlled";
export const HYBRID = "hybrid";

const POLICY_PREFIX = "[VM-STATE] policy=";
const STATE_PREFIX = "[VM-STATE] state=";
const DECLINED = "[VM-STATE] decision=declined";
// A guest that actually started VM publishes the VM shadow seam: Coherent Memory declines the
// host shadow (the software TLB follows the guest's tables), Routed Memory installs one.
const VM_STARTED = ["[XLATE] VM-SHADOW DECLINED", "[NW-VM-SHADOW] INSTALLED"];

const POLICY_RE = /^\[VM-STATE\] policy=([a-z-]+) source=(.*?)(?: default_here=(.*?))? \(#1897, #3451\)\s*$/gm;
// Tolerant of a bare `state=<name>` line (older fixtures); the emulator always adds source.
// The second alternative admits any other trailing text after a complete state name, so a
// `state=forced-zero (failed VM) ...` variant is still read rather than silently skipped -- a
// missed forced-zero would let a failed-VM run pass. `(?![a-z-])` keeps the name whole.
const STATE_RE = /^\[VM-STATE\] state=([a-z-]+)(?![a-z-])(?:(?: source=(.*?))?(?: \(#1897\))?\s*$|.*$)/gm;
const ARCH_VM_RE = /^\[ARCHITECTURE\] architecture=coherent\b.*?\bvm=(on|off)\b/gm;

export interface VmEvidence {
  policy: string | null;
  policySource: string | null;
  states: Array<[string, string | undefined]>;
  state: string | null;
  declined: boolean;
  vmStarted: boolean;
  /** "on"/"off" from the last Coherent [ARCHITECTURE] line. */
  architectureVm: string | null;
}

export function readVmEvidence(logText: string): VmEvidence {
  const policies = [...logText.matchAll(POLICY_RE)];
  const last = policies.length ? policies[policies.length - 1] : undefined;
  const states = [...logText.matchAll(STATE_RE)].map((m) => [m[1], m[2]] as [string, string | undefined]);
  const archLines = [...logText.matchAll(ARCH_VM_RE)];
  const arch = archLines.length ? archLines[archLines.length - 1] : undefined;
  return {
    policy: last ? last[1] : null,
    policySource: last ? last[2] : null,
    states,
    state: states.length ? states[states.length - 1][0] : null,
    declined: logText.includes(DECLINED),
    vmStarted: VM_STARTED.some((w) => logText.includes(w)),
    architectureVm: arch ? arch[1] : null,
  };
}

/**
 * FAIL reasons for one boot log; empty means the receipts agree with each other.
 *
 * `expect`: null accepts either policy; "hybrid" or "guest-controlled" requires that policy.
 * `diskAsksForVm`: true when the medium's saved setting asks for VM (or has no record): a hybrid
 * run must then show the decline and a guest-controlled run must show VM starting. false is the
 * inverse (a disk saved with VM off). null checks neither.
 */
export function vmPolicyFailures(logText: string, opts: {
  expect?: string | null; diskAsksForVm?: boolean | null;
} = {}): string[] {
  const expect = opts.expect ?? null;
  const diskAsksForVm = opts.diskAsksForVm ?? null;
  const ev = readVmEvidence(logText);
  const fail: string[] = [];
  if (ev.states.some(([s]) => s === "forced-zero")) fail.push("ran the forced-zero (failed-VM) state");
  if (ev.policy === null) {
    fail.push(`missing ${POLICY_PREFIX} receipt (pre-#3451 binary or no finalize)`);
    return fail;
  }
  if (expect !== null && ev.policy !== expect) {
    fail.push(`policy=${ev.policy} source=${ev.policySource}, expected policy=${expect}`);
  }
  if (ev.policy === GUEST_CONTROLLED) {
    if (ev.state !== null && ev.state !== GUEST_CONTROLLED) fail.push(`policy=guest-controlled but state=${ev.state}`);
    if (ev.state === null && diskAsksForVm !== null) fail.push(`missing ${STATE_PREFIX}guest-controlled`);
    if (ev.declined) fail.push(`policy=guest-controlled but ${DECLINED} was printed`);
    if (ev.architectureVm === "off") fail.push("policy=guest-controlled but [ARCHITECTURE] vm=off");
    if (diskAsksForVm === true && !ev.vmStarted) {
      fail.push(`guest-controlled and the disk asks for VM, but no VM-shadow publication receipt (${VM_STARTED.join(" / ")})`);
    }
    if (diskAsksForVm === false && ev.vmStarted) fail.push("disk saved VM off, but the guest started VM");
  } else if (ev.policy === HYBRID) {
    if (ev.state !== null && ev.state === GUEST_CONTROLLED) fail.push("policy=hybrid but state=guest-controlled");
    if (ev.state === null && diskAsksForVm !== null) fail.push(`missing ${STATE_PREFIX}hybrid`);
    else if (ev.state !== null && ev.state !== HYBRID) fail.push(`policy=hybrid but state=${ev.state} (a hybrid fallback ran)`);
    if (ev.architectureVm === "on") fail.push("policy=hybrid but [ARCHITECTURE] vm=on");
    if (diskAsksForVm === true && !ev.declined) fail.push(`missing ${DECLINED} (the disk asks for VM)`);
    if (diskAsksForVm === false && ev.declined) fail.push("disk saved VM off, but the hybrid declined a VM request");
  } else {
    fail.push(`unknown policy=${ev.policy}`);
  }
  return fail;
}

/**
 * The default 9.2.2 product-path check the packaged-WebView specs share (#3675).
 *
 * Scope: one managed log can hold more than one emulator launch, and each launch prints its
 * receipts with `[VM-STATE] policy=` first. The check reads only the text from the LAST policy
 * line on, so the last launch decides and an earlier launch's VM-shadow or decline line cannot
 * satisfy or fail the current one. With no policy line the whole log is passed through and the
 * port reports the missing receipt.
 *
 * Within that launch it requires the last Coherent [ARCHITECTURE] line (the same line the port
 * reads) to be `source=default rom=v02.28 vm=<on|off>`, then applies vmPolicyFailures with
 * expect=guest-controlled. The packaged app does not set NS_M18_GUEST_VM_OFF, so on this exact
 * scope the #3451 default must be guest-controlled. The port then refuses `vm=off`, a decline,
 * forced-zero, or a non-guest-controlled `state=`.
 *
 * WHY the VM-started witness when `vm=on`: the policy and [ARCHITECTURE] receipts are printed
 * before the first guest instruction, so on their own they prove only the launch-time policy.
 * When `vm=on` the check passes diskAsksForVm=true. That makes the port require
 * `[VM-STATE] state=guest-controlled` and a VM-shadow publication (`[XLATE] VM-SHADOW DECLINED`
 * on Coherent Memory, which both phases' passing runs on 2026-12-03 printed before
 * `[READY] desktop settled`). Both phases' media (a fresh iso-922 install and the import source)
 * have VM on in their Memory control panel. A disk saved with VM off would fail here; such a lane
 * must call vmPolicyFailures with diskAsksForVm=false itself.
 * Returns FAIL reasons; empty means pass.
 */
export function defaultProductVmFailures(logText: string): string[] {
  // The emulator prints policy then [ARCHITECTURE]; the Python fixtures put [ARCHITECTURE] first.
  // Accept either order: the launch starts at the last policy line, or at an [ARCHITECTURE] line
  // between the previous launch's policy line and it.
  const policyStarts = [...logText.matchAll(/^\[VM-STATE\] policy=/gm)].map((m) => m.index);
  let start = 0;
  if (policyStarts.length) {
    const last = policyStarts[policyStarts.length - 1];
    const previous = policyStarts.length > 1 ? policyStarts[policyStarts.length - 2] : -1;
    const archBefore = [...logText.matchAll(/^\[ARCHITECTURE\] architecture=/gm)]
      .map((m) => m.index).filter((i) => i > previous && i < last);
    start = archBefore.length ? archBefore[archBefore.length - 1] : last;
  }
  const launch = logText.slice(start);
  const archLines = [...launch.matchAll(/^\[ARCHITECTURE\] architecture=coherent\b.*$/gm)];
  const arch = archLines.length ? archLines[archLines.length - 1][0] : "";
  const fail: string[] = [];
  if (!/^\[ARCHITECTURE\] architecture=coherent source=default rom=v02\.28 vm=(on|off) /.test(arch)) {
    fail.push(`last [ARCHITECTURE] line is not architecture=coherent source=default rom=v02.28 vm=<on|off>: ${arch || "absent"}`);
  }
  const vmOn = readVmEvidence(launch).architectureVm === "on";
  return fail.concat(vmPolicyFailures(launch, { expect: GUEST_CONTROLLED, diskAsksForVm: vmOn ? true : null }));
}
