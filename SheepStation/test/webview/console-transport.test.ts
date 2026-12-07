import { describe, expect, it } from "vitest";
import {
  MAC_ADB_KEYCODES,
  macAdbKeyForChar,
  parseVmConsoleTransport,
  requestedConsoleTransport,
  translatedKeyWasPairedForTransport,
} from "./console-transport.ts";

describe("console-transport helpers", () => {
  it("parses VmConsoleTransport camelCase IPC replies as sdl3", () => {
    expect(parseVmConsoleTransport({ consoleTransport: "sdl3" })).toBe("sdl3");
    expect(parseVmConsoleTransport({})).toBe("sdl3");
  });

  it("resolves sdl3 regardless of legacy NS_CONSOLE_TRANSPORT overrides", () => {
    expect(requestedConsoleTransport({})).toBe("sdl3");
    expect(requestedConsoleTransport({ NS_CONSOLE_TRANSPORT: "novnc" })).toBe("sdl3");
    expect(requestedConsoleTransport({ NS_CONSOLE_TRANSPORT: "SDL3" })).toBe("sdl3");
  });

  it("matches paired key delivery traces for SDL3", () => {
    const vncLog = "VNC key down sdl=1 mac=0x37\nVNC key up sdl=1 mac=0x37\n";
    expect(translatedKeyWasPairedForTransport(vncLog, "37", "sdl3")).toBe(true);

    const sdlLog = "SDL key down sdl=1 mac=0x00\nSDL key up sdl=1 mac=0x00\n";
    expect(translatedKeyWasPairedForTransport(sdlLog, "00", "sdl3")).toBe(true);
  });

  it("maps ASCII characters and chords to Apple Extended Keyboard II raw ADB keycodes", () => {
    expect(MAC_ADB_KEYCODES.command).toBe(0x37);
    expect(MAC_ADB_KEYCODES.shift).toBe(0x38);
    expect(MAC_ADB_KEYCODES.escape).toBe(0x35);
    expect(macAdbKeyForChar("a")).toEqual({ keycode: 0x00, shift: false });
    expect(macAdbKeyForChar("M")).toEqual({ keycode: 0x2e, shift: true });
    expect(macAdbKeyForChar("9")).toEqual({ keycode: 0x19, shift: false });
    expect(macAdbKeyForChar(".")).toEqual({ keycode: 0x2f, shift: false });
    expect(macAdbKeyForChar("-")).toEqual({ keycode: 0x1b, shift: false });
    expect(macAdbKeyForChar(" ")).toEqual({ keycode: 0x31, shift: false });
  });
});
