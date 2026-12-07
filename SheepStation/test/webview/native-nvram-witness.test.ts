import { describe, expect, it } from "vitest";
import { nativeServiceWitness } from "./native-nvram-witness";

const raw = { nonce: "deadbeef", nvramService: {
  status: "readable", view: "guest-logical-memory", valueHex: "000f00a8",
} };
describe("golden native service evidence", () => {
  it("requires a positive service ON and a measured null pointer OFF", () => {
    expect(nativeServiceWitness(raw, true, "/owned/boot.log").verdict).toBe("PASS");
    expect(nativeServiceWitness(raw, false, "/owned/boot.log").verdict).toBe("FAIL");
    const off = { ...raw, nvramService: { ...raw.nvramService, valueHex: "00000000" } };
    expect(nativeServiceWitness(off, false, "/owned/boot.log").verdict).toBe("PASS");
    expect(nativeServiceWitness(off, true, "/owned/boot.log").verdict).toBe("FAIL");
  });
  it("never treats unavailable or wrong-realm evidence as a measured zero", () => {
    for (const snapshot of [null, {}, { ...raw, nonce: "" },
      { ...raw, nvramService: { ...raw.nvramService, status: "unreadable" } },
      { ...raw, nvramService: { ...raw.nvramService, view: "host-physical" } },
      { ...raw, nvramService: { ...raw.nvramService, valueHex: "broken" } }]) {
      expect(nativeServiceWitness(snapshot, false, "/owned/boot.log").verdict).toBe("UNMEASURED");
    }
  });
});
