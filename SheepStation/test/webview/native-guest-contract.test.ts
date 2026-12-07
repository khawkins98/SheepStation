import { describe, expect, it } from "vitest";
import { nativeGoldenGuest } from "./native-guest-contract.ts";

describe("native golden declared guest arm", () => {
  it("keeps every 9.2.2 identity default", () => {
    expect(nativeGoldenGuest()).toMatchObject({ id: "macos922", name: "Mac OS 9.2.2", sysv: "0922",
      family: "v02.28", romMd5: "d69b40cf8fe0fa00c98c75dd41e888d4", journeyName: "WebView 9.2.2 Journey" });
  });
  it("requires the exact 9.2.1 arm when explicitly requested", () => {
    expect(nativeGoldenGuest("921")).toMatchObject({ id: "macos921", name: "Mac OS 9.2.1", sysv: "0921",
      family: "v02.24", romMd5: "f97d43821fea307578697a64b1705f8b", journeyName: "WebView 9.2.1 Journey" });
  });
  it("does not substitute generic or ROM-derived guest expectations", () => {
    for (const value of ["9", "923", "v02.24", "Mac OS ROM 8.4"]) {
      expect(() => nativeGoldenGuest(value)).toThrow("Unknown native golden guest release");
    }
  });
});
