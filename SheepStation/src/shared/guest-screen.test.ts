import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import { GuestScreenObservations, parseGuestScreenSize } from "./guest-screen.ts";

const snapshot = (width: unknown, height: unknown) => JSON.stringify({ schemaVersion: 1, screen: { width, height } });

describe("observed guest screen geometry", () => {
  it("admits bounded positive integer guest geometry, not viewport or proposal fields", () => {
    expect(parseGuestScreenSize(snapshot(800, 600))).toEqual({ width: 800, height: 600 });
    for (const raw of ["", "broken", "null", "[]", snapshot(0, 600), snapshot(-1, 600),
      snapshot(800, 0), snapshot(800, 8193), snapshot(800.5, 600), snapshot("800", 600),
      JSON.stringify({ schemaVersion: 1, snapshotStatus: "UNAVAILABLE", screen: { width: 800, height: 600 } }),
      JSON.stringify({ schemaVersion: 1, phase: "complete", currentWidth: 1152, currentHeight: 900,
        targetWidth: 800, targetHeight: 600, viewportWidth: 902, viewportHeight: 702 }),
    ]) expect(parseGuestScreenSize(raw)).toBeNull();
  });

  it("retains last observed size on refusal and follows direct guest changes", () => {
    const cache = new GuestScreenObservations(), generation = cache.begin("mac");
    expect(cache.label("mac")).toBe("Display");
    cache.observe("mac", generation, snapshot(1152, 900));
    cache.observe("mac", generation, "{}");
    expect(cache.label("mac")).toBe("1152×900");
    cache.observe("mac", generation, snapshot(800, 600));
    expect(cache.label("mac")).toBe("800×600");
  });

  it("rejects late replies after exit and replacement without contaminating another Mac", () => {
    const cache = new GuestScreenObservations(), old = cache.begin("mac");
    cache.observe("mac", old, snapshot(1152, 900));
    cache.clear("mac");
    cache.observe("mac", old, snapshot(902, 702));
    expect(cache.label("mac")).toBe("Display");
    const replacement = cache.begin("mac"), other = cache.begin("other");
    cache.observe("mac", replacement, snapshot(800, 600));
    cache.observe("mac", old, snapshot(902, 702));
    cache.observe("other", other, snapshot(640, 480));
    expect(cache.label("mac")).toBe("800×600");
    expect(cache.label("other")).toBe("640×480");
    expect(cache.isCurrent("mac", old)).toBe(false);
  });

  it("wires native resolution into Browse while chrome uses only observed geometry", () => {
    expect(mainTs).toMatch(/case "view\.resolution":\s+await chooseSdl3Resolution\(vmId\);/);
    expect(mainTs).toContain("handleSdl3ResizeRequested(vmId, frame.width, frame.height, true)");
    expect(mainTs).toContain("controller.request(width, height, browse)");
    expect(mainTs).toContain("const resLabel = sdl3GuestScreens.label(vm.id)");
    expect(mainTs).not.toContain("sdl3LastRequestedDisplaySize");
  });
});
