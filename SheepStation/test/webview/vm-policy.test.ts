import { describe, expect, it } from "vitest";
import { defaultProductVmFailures, readVmEvidence, vmPolicyFailures } from "./vm-policy";

// Fixtures copied from SheepShaver/e2e/tests/test_vm_policy.py so both ports see the same logs.
const DEFAULT_ON = [
  "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on xlate=requested",
  "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)",
  "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
  "[XLATE] VM-SHADOW DECLINED ea=00000000 pa=00000000 pages=00000001 -- x",
].join("\n");
const HYBRID_64 = [
  "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=off xlate=requested",
  "[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
  "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
  "[VM-STATE] state=hybrid source=default(out-of-scope: 64MiB) (disk setting decides; ON is declined) (#1897)",
].join("\n");
const PINNED = [
  "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 default_here=guest-controlled (#1897, #3451)",
  "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
  "[VM-STATE] state=hybrid source=NS_M18_GUEST_VM_OFF=1 (disk setting decides; ON is declined) (#1897)",
].join("\n");

describe("vm policy receipts (port of sse2e/vm_policy.py, #3451/#3675)", () => {
  it("reads the default guest-controlled run", () => {
    const ev = readVmEvidence(DEFAULT_ON);
    expect([ev.policy, ev.state, ev.architectureVm]).toEqual(["guest-controlled", "guest-controlled", "on"]);
    expect(ev.vmStarted && !ev.declined).toBe(true);
    expect(vmPolicyFailures(DEFAULT_ON, { diskAsksForVm: true })).toEqual([]);
  });
  it("reads the out-of-scope hybrid and the explicit pin", () => {
    expect(readVmEvidence(HYBRID_64).policySource).toBe("default(out-of-scope: 64MiB)");
    expect(vmPolicyFailures(HYBRID_64, { diskAsksForVm: true })).toEqual([]);
    expect(readVmEvidence(PINNED).policySource).toBe("NS_M18_GUEST_VM_OFF=1");
    expect(vmPolicyFailures(PINNED, { expect: "hybrid", diskAsksForVm: true })).toEqual([]);
  });
  it("fails an expect mismatch", () => {
    expect(vmPolicyFailures(DEFAULT_ON, { expect: "hybrid" }).join()).toContain("expected policy=hybrid");
    expect(vmPolicyFailures(HYBRID_64, { expect: "guest-controlled" }).join()).toContain("expected policy=guest-controlled");
  });
  it("requires the witness the policy implies", () => {
    expect(vmPolicyFailures(`${DEFAULT_ON}\n[VM-STATE] decision=declined x\n`)).not.toEqual([]);
    const noStart = DEFAULT_ON.replace("[XLATE] VM-SHADOW DECLINED", "[XLATE] other");
    expect(vmPolicyFailures(noStart, { diskAsksForVm: true }).join()).toContain("VM-shadow");
    expect(vmPolicyFailures(noStart, { diskAsksForVm: false })).toEqual([]);
    const noDecline = HYBRID_64.replace("[VM-STATE] decision=declined", "[VM-STATE] other");
    expect(vmPolicyFailures(noDecline, { diskAsksForVm: true }).join()).toContain("decision=declined");
  });
  it("refuses disagreeing [ARCHITECTURE] vm=, state=, forced-zero and a missing policy receipt", () => {
    expect(vmPolicyFailures(DEFAULT_ON.replace("vm=on", "vm=off")))
      .toContain("policy=guest-controlled but [ARCHITECTURE] vm=off");
    expect(vmPolicyFailures(HYBRID_64.replace("vm=off", "vm=on"))).toContain("policy=hybrid but [ARCHITECTURE] vm=on");
    expect(vmPolicyFailures(DEFAULT_ON.replace("state=guest-controlled", "state=switched-off")).join())
      .toContain("policy=guest-controlled but state=switched-off");
    expect(vmPolicyFailures(`${HYBRID_64}\n[VM-STATE] state=forced-zero source=x (#1897)`).join()).toContain("forced-zero");
    expect(vmPolicyFailures("[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=off x").join())
      .toContain("missing [VM-STATE] policy=");
  });
});

describe("default 9.2.2 product-path check (#3675)", () => {
  it("passes the post-#3451 default and rejects the pre-#3451 hybrid on this scope", () => {
    expect(defaultProductVmFailures(DEFAULT_ON)).toEqual([]);
    expect(defaultProductVmFailures(HYBRID_64).join()).toContain("expected policy=guest-controlled");
  });
  it("requires the Coherent v02.28 [ARCHITECTURE] receipt", () => {
    expect(defaultProductVmFailures(DEFAULT_ON.replace("rom=v02.28", "rom=v02.27")).join())
      .toContain("last [ARCHITECTURE] line is not");
  });
  it("fails a missing policy line and vm=off", () => {
    const noPolicy = DEFAULT_ON.split("\n").filter((l) => !l.startsWith("[VM-STATE] policy=")).join("\n");
    expect(defaultProductVmFailures(noPolicy).join()).toContain("missing [VM-STATE] policy=");
    expect(defaultProductVmFailures(DEFAULT_ON.replace("vm=on", "vm=off")))
      .toContain("policy=guest-controlled but [ARCHITECTURE] vm=off");
  });
  it("requires the guest to have started VM when vm=on", () => {
    const noStart = DEFAULT_ON.replace("[XLATE] VM-SHADOW DECLINED", "[XLATE] other");
    expect(defaultProductVmFailures(noStart).join()).toContain("VM-shadow");
    const noState = DEFAULT_ON.split("\n").filter((l) => !l.startsWith("[VM-STATE] state=")).join("\n");
    expect(defaultProductVmFailures(noState).join()).toContain("missing [VM-STATE] state=guest-controlled");
  });
  it("passes a CRLF log", () => {
    expect(defaultProductVmFailures(`${DEFAULT_ON.replace(/\n/g, "\r\n")}\r\n`)).toEqual([]);
  });
  it("lets the last launch of a two-boot (Restart) log decide", () => {
    // A first launch whose receipts would fail on their own, then a clean default launch.
    expect(defaultProductVmFailures(`${HYBRID_64}\n${DEFAULT_ON}`)).toEqual([]);
    // Reversed: the last launch is the hybrid one, so the check fails, and the earlier launch's
    // VM-shadow line cannot stand in for it.
    expect(defaultProductVmFailures(`${DEFAULT_ON}\n${HYBRID_64}`).join()).toContain("expected policy=guest-controlled");
    const secondNoStart = `${DEFAULT_ON}\n${DEFAULT_ON.replace("[XLATE] VM-SHADOW DECLINED", "[XLATE] other")}`;
    expect(defaultProductVmFailures(secondNoStart).join()).toContain("VM-shadow");
  });
});

describe("state line variants (red team on #3677)", () => {
  it("reads forced-zero even with trailing text that is not source=", () => {
    const log = `${DEFAULT_ON}\n[VM-STATE] state=forced-zero (failed VM; StartVM gave up) (#1897)\n`;
    expect(readVmEvidence(log).state).toBe("forced-zero");
    expect(vmPolicyFailures(log).join()).toContain("forced-zero");
    expect(readVmEvidence(DEFAULT_ON).states[0][1]).toBe("default(scope=exact-v02.28/coherent/256MiB)");
  });
});
