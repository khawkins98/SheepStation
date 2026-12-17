/**
 * Console-transport-aware supervisor & SDL3 window helpers (#3815).
 *
 * Bridges the Library supervisor WebView (`main`), Tauri window/RPC commands,
 * SDL3 input-delivery log witnesses, and macOS native menu/toolbar verification
 * (`host-menu-check.sh --process SheepShaver --check-toolbar`).
 */
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { parseSdl3CpuPercent, parseSdl3PresentFrames } from "../../src/shared/sdl3-console.ts";
import { waitForFreshDisplayed } from "./fresh-element.ts";

export type ConsoleTransportKind = "sdl3";

export interface Sdl3WindowFrame {
  x: number;
  y: number;
  width: number;
  height: number;
  position_valid: boolean;
  fullscreen: boolean;
  display_width?: number | null;
  display_height?: number | null;
}

export interface DisplayResizeSnapshot {
  sequence: number;
  phase: string;
  currentWidth: number;
  currentHeight: number;
  targetWidth: number;
  targetHeight: number;
  viewportWidth: number;
  viewportHeight: number;
  allChoices?: boolean;
  queueMs: number | null;
  beginMs: number | null;
  setMs: number | null;
  deferredMs: number | null;
  endMs: number | null;
  choices: Array<{ width: number; height: number; bits: number }>;
}

/** Resolve requested Console transport (`sdl3` is the sole transport after noVNC retirement). */
export function requestedConsoleTransport(_env: NodeJS.ProcessEnv = process.env): ConsoleTransportKind {
  return "sdl3";
}

/** Match paired key down/up markers in SDL3/ADB/RPC input trace logs. */
export function translatedKeyWasPairedForTransport(
  trace: string,
  macKeycode: string,
  _transport: ConsoleTransportKind = "sdl3",
): boolean {
  return new RegExp(`(?:SDL|ADB|RPC|VNC) key down .*mac=0x${macKeycode}`).test(trace) &&
    new RegExp(`(?:SDL|ADB|RPC|VNC) key up .*mac=0x${macKeycode}`).test(trace);
}

/** Apple Extended Keyboard II raw ADB keycodes matching shared/SDL/video_sdl3.cpp. */
export const MAC_ADB_KEYCODES = {
  control: 0x36,
  command: 0x37,
  shift: 0x38,
  option: 0x3a,
  escape: 0x35,
  tab: 0x30,
  space: 0x31,
  returnKey: 0x24,
  backspace: 0x33,
  left: 0x3b,
  right: 0x3c,
  down: 0x3d,
  up: 0x3e,
} as const;

const MAC_ADB_CHAR_MAP: Record<string, number> = {
  a: 0x00, b: 0x0b, c: 0x08, d: 0x02, e: 0x0e, f: 0x03, g: 0x05, h: 0x04,
  i: 0x22, j: 0x26, k: 0x28, l: 0x25, m: 0x2e, n: 0x2d, o: 0x1f, p: 0x23,
  q: 0x0c, r: 0x0f, s: 0x01, t: 0x11, u: 0x20, v: 0x09, w: 0x0d, x: 0x07,
  y: 0x10, z: 0x06,
  "1": 0x12, "2": 0x13, "3": 0x14, "4": 0x15, "5": 0x17,
  "6": 0x16, "7": 0x1a, "8": 0x1c, "9": 0x19, "0": 0x1d,
  "-": 0x1b, "=": 0x18, "[": 0x21, "]": 0x1e, "\\": 0x2a,
  ";": 0x29, "'": 0x27, ",": 0x2b, ".": 0x2f, "/": 0x2c, "`": 0x32,
  " ": 0x31, "\t": 0x30, "\n": 0x24, "\r": 0x24,
};

export function macAdbKeyForChar(ch: string): { keycode: number; shift: boolean } {
  const lower = ch.toLowerCase();
  const keycode = MAC_ADB_CHAR_MAP[lower];
  if (keycode === undefined) {
    throw new Error(`No Mac ADB keycode mapping for character: ${JSON.stringify(ch)}`);
  }
  const shift = ch !== lower && ch >= "A" && ch <= "Z";
  return { keycode, shift };
}

/** Parse the `get_vm_console_transport` IPC payload (`VmConsoleTransport`). */
export function parseVmConsoleTransport(payload: unknown): ConsoleTransportKind {
  if (!payload || typeof payload !== "object") return "sdl3";
  const record = payload as { consoleTransport?: unknown };
  return record.consoleTransport === "sdl3" ? "sdl3" : "sdl3";
}

/** Query the Tauri backend for the VM's active Console transport. */
export async function getVmConsoleTransport(vmId: string): Promise<ConsoleTransportKind> {
  const { browser } = await import("@wdio/globals");
  const result = await browser.execute(async (id: string) => {
    const api = (
      window as unknown as {
        __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
      }
    ).__TAURI_INTERNALS__;
    return await api.invoke("get_vm_console_transport", { id });
  }, vmId);
  return parseVmConsoleTransport(result);
}

/** Wait until the Library detail pane renders `.sdl3-running-panel` for `vmId`. */
export async function waitForSdl3RunningPanel(vmId: string, timeout = 30_000): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.tauri.switchWindow("main");
  await waitForFreshDisplayed(`.sdl3-running-panel [data-id="${vmId}"]`, {
    what: "Library running Mac controls",
    timeout,
  });
}

/** Read the live SDL3 window geometry via `get_vm_window_frame`. */
export async function sdl3WindowFrame(vmId: string): Promise<Sdl3WindowFrame> {
  const { browser } = await import("@wdio/globals");
  return browser.execute(async (id: string) => {
    const api = (
      window as unknown as {
        __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
      }
    ).__TAURI_INTERNALS__;
    return await api.invoke("get_vm_window_frame", { id }) as Sdl3WindowFrame;
  }, vmId) as unknown as Promise<Sdl3WindowFrame>;
}

/** Set the live SDL3 window geometry via `set_vm_window_frame`. */
export async function setSdl3WindowFrame(
  vmId: string,
  frame: { x: number; y: number; width: number; height: number; setPos: boolean },
): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.execute(
    async (args: { id: string; x: number; y: number; width: number; height: number; setPos: boolean }) => {
      const api = (
        window as unknown as {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
        }
      ).__TAURI_INTERNALS__;
      await api.invoke("set_vm_window_frame", args);
    },
    { id: vmId, ...frame },
  );
}

/** Read or advance `rpc_display_resize` from the Library WebView. */
export async function sdl3DisplayResizeState(
  vmId: string,
  action = 0,
  ticket = 0,
  width = 0,
  height = 0,
): Promise<DisplayResizeSnapshot> {
  const { browser } = await import("@wdio/globals");
  const raw = await browser.execute(
    async (args: { id: string; action: number; ticket: number; width: number; height: number }) => {
      const api = (
        window as unknown as {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<string> };
        }
      ).__TAURI_INTERNALS__;
      return await api.invoke("rpc_display_resize", args);
    },
    { id: vmId, action, ticket, width, height },
  );
  return JSON.parse(raw) as DisplayResizeSnapshot;
}

export async function sendSdl3Pointer(vmId: string, x: number, y: number): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.execute(
    async (args: { id: string; x: number; y: number }) => {
      const api = (
        window as unknown as {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
        }
      ).__TAURI_INTERNALS__;
      await api.invoke("ui_test_send_sdl3_pointer", args);
    },
    { id: vmId, x: Math.round(x), y: Math.round(y) },
  );
}

export async function sendSdl3Button(vmId: string, button: number, down: boolean): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.execute(
    async (args: { id: string; button: number; down: boolean }) => {
      const api = (
        window as unknown as {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
        }
      ).__TAURI_INTERNALS__;
      await api.invoke("ui_test_send_sdl3_button", args);
    },
    { id: vmId, button, down },
  );
}

export async function sendSdl3Key(vmId: string, macKeycode: number, down: boolean): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.execute(
    async (args: { id: string; macKeycode: number; down: boolean }) => {
      const api = (
        window as unknown as {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
        }
      ).__TAURI_INTERNALS__;
      await api.invoke("ui_test_send_sdl3_key", args);
    },
    { id: vmId, macKeycode, down },
  );
}

export async function sendSdl3KeyChord(vmId: string, macKeycodes: number[]): Promise<void> {
  for (const code of macKeycodes) {
    await sendSdl3Key(vmId, code, true);
  }
  for (let index = macKeycodes.length - 1; index >= 0; index -= 1) {
    await sendSdl3Key(vmId, macKeycodes[index], false);
  }
}

export async function typeSdl3Text(vmId: string, text: string, delayMs = 60): Promise<void> {
  const { browser } = await import("@wdio/globals");
  for (const ch of text) {
    const { keycode, shift } = macAdbKeyForChar(ch);
    if (shift) {
      await sendSdl3KeyChord(vmId, [MAC_ADB_KEYCODES.shift, keycode]);
    } else {
      await sendSdl3KeyChord(vmId, [keycode]);
    }
    if (delayMs > 0) await browser.pause(delayMs);
  }
}

export async function readSdl3Stats(vmId: string): Promise<{ raw: string; cpuPct: number | null; presentFrames: number | null }> {
  const { browser } = await import("@wdio/globals");
  const raw = await browser.execute(async (id: string) => {
    const api = (
      window as unknown as {
        __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
      }
    ).__TAURI_INTERNALS__;
    return String(await api.invoke("rpc_get_stats", { id }));
  }, vmId);
  return {
    raw,
    cpuPct: parseSdl3CpuPercent(raw),
    presentFrames: parseSdl3PresentFrames(raw),
  };
}

export async function emitSdl3ResizeRequested(vmId: string, width: number, height: number): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.execute(
    async (args: { id: string; width: number; height: number }) => {
      const api = (
        window as unknown as {
          __TAURI_INTERNALS__: { invoke: (command: string, args: object) => Promise<unknown> };
        }
      ).__TAURI_INTERNALS__;
      await api.invoke("plugin:event|emit_to", {
        target: { kind: "WebviewWindow", label: "main" },
        event: "sdl3-console-event",
        payload: {
          id: args.id,
          event: { event: "resize_requested", seq: Date.now(), width: args.width, height: args.height },
        },
      });
    },
    { id: vmId, width: Math.round(width), height: Math.round(height) },
  );
}

export async function requestSdl3CloseModal(vmId: string): Promise<void> {
  const { browser } = await import("@wdio/globals");
  await browser.execute((id: string) => {
    window.dispatchEvent(new CustomEvent("ns-ui-test-request-sdl3-close", { detail: id }));
  }, vmId);
}

export interface HostMenuCheckResult {
  status: number | null;
  stdout: string;
  stderr: string;
  evidence: unknown | null;
}

/**
 * Invoke `SheepStation/test/host-menu-check.sh` against either `SheepStation`
 * or the Option B helper (`--process SheepShaver --check-toolbar`).
 */
export function runHostMenuCheck(options: {
  processName?: string;
  processId?: number;
  checkToolbar?: boolean;
  jsonOut?: string;
  scriptPath?: string;
} = {}): HostMenuCheckResult {
  const script = options.scriptPath ?? path.resolve(process.cwd(), "test", "host-menu-check.sh");
  const args: string[] = [];
  if (options.processName) args.push("--process", options.processName);
  if (options.processId !== undefined) args.push("--pid", String(options.processId));
  if (options.checkToolbar) args.push("--check-toolbar");
  if (options.jsonOut) args.push("--json", options.jsonOut);
  const result = spawnSync(script, args, { encoding: "utf8", timeout: 20_000 });
  let evidence: unknown | null = null;
  if (options.jsonOut && fs.existsSync(options.jsonOut)) {
    try {
      evidence = JSON.parse(fs.readFileSync(options.jsonOut, "utf8"));
    } catch {
      evidence = null;
    }
  }
  return {
    status: result.status,
    stdout: result.stdout ?? "",
    stderr: result.stderr ?? "",
    evidence,
  };
}
