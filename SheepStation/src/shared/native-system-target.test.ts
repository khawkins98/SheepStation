import { describe, expect, it } from "vitest";
import { nativeSystemTarget } from "./native-system-target.ts";

describe("declared native system target", () => {
  it("preserves the 9.2.2 default and historical missing intent", () => {
    for (const value of [undefined, null, "", "macos922"]) {
      expect(nativeSystemTarget(value)).toEqual({ id: "macos922", name: "Mac OS 9.2.2", sysv: "0922" });
    }
  });
  it("records explicit 9.2.1 intent with its exact guest witness", () => {
    expect(nativeSystemTarget("macos921")).toEqual({ id: "macos921", name: "Mac OS 9.2.1", sysv: "0921" });
  });
  it("refuses unsupported OS values and ROM identities as OS evidence", () => {
    for (const value of ["macos9", "macos923", "v02.24", "rom-newworld-921", "Mac OS ROM 8.4"]) {
      expect(() => nativeSystemTarget(value)).toThrow("Choose Mac OS 9.2.1 or 9.2.2");
    }
  });
});
