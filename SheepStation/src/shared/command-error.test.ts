import { describe, expect, it } from "vitest";
import { errorCode, errorMessage, isCommandError } from "./command-error.ts";

describe("command-error helpers (#98 4D)", () => {
  it("recognizes structured CommandError objects and extracts code and message", () => {
    const err = { code: "emulator_unavailable", message: "SheepShaver binary does not exist" };
    expect(isCommandError(err)).toBe(true);
    expect(errorCode(err)).toBe("emulator_unavailable");
    expect(errorMessage(err)).toBe("SheepShaver binary does not exist");
  });

  it("handles legacy strings, Error instances, and nullish values safely", () => {
    expect(isCommandError("plain error")).toBe(false);
    expect(errorCode("plain error")).toBeNull();
    expect(errorMessage("plain error")).toBe("plain error");

    const jsErr = new Error("boom");
    expect(isCommandError(jsErr)).toBe(false);
    expect(errorCode(jsErr)).toBeNull();
    expect(errorMessage(jsErr)).toBe("Error: boom");

    expect(errorMessage(null)).toBe("");
    expect(errorMessage(undefined)).toBe("");
    expect(errorMessage({ message: "object detail" })).toBe("object detail");
  });
});
