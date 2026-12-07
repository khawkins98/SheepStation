import { describe, expect, it } from "vitest";
import { bindMatchDeviceDisplay, customScreenPreference } from "./custom-resolution.ts";

describe("customScreenPreference", () => {
  it("keeps a host's exact logical width without pixel alignment loss", () => {
    expect(customScreenPreference(1470, 956)).toBe("win/1470/956");
    expect(customScreenPreference("1728", "1117")).toBe("win/1728/1117");
  });

  it("bounds both dimensions and handles incomplete numeric inputs", () => {
    expect(customScreenPreference(6000, 4000)).toBe("win/4095/3000");
    expect(customScreenPreference(100, 100)).toBe("win/320/240");
    expect(customScreenPreference("", "NaN")).toBe("win/800/600");
  });
});

describe("Match Device Display", () => {
  it("requests one save containing both new dimensions", () => {
    const button = new EventTarget();
    const widthInput = Object.assign(new EventTarget(), { value: "800" });
    const heightInput = Object.assign(new EventTarget(), { value: "600" });
    const saves: string[] = [];
    const save = () => saves.push(customScreenPreference(widthInput.value, heightInput.value));
    widthInput.addEventListener("change", save);
    heightInput.addEventListener("change", save);
    bindMatchDeviceDisplay(button, widthInput, heightInput, { width: 1470, height: 956 });

    button.dispatchEvent(new Event("click"));

    expect(saves).toEqual(["win/1470/956"]);
    expect(widthInput.value).toBe("1470");
    expect(heightInput.value).toBe("956");
  });
});
