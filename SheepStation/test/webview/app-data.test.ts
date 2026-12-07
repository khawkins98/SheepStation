import { describe, expect, it, vi } from "vitest";
import fs from "node:fs";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { UI_TEST_APP_HOME_ENV, UI_TEST_APP_HOME_MARKER, uiTestAppEnv, uiTestAppHome } from "./app-data.ts";

describe("UI-test app home (#3712)", () => {
  it("defaults to a sibling of the isolated library", () => {
    expect(uiTestAppHome({}, "/tmp/run-1/VMs")).toBe("/tmp/run-1/ui-test-app-home");
  });

  it("honours the explicit harness override", () => {
    expect(uiTestAppHome({ [UI_TEST_APP_HOME_ENV]: "/tmp/x/home" }, "/tmp/run-1/VMs")).toBe("/tmp/x/home");
  });

  it("redirects only Foundation's home and SheepSSL state dir, never $HOME, and defaults UI acceptance to SDL3", () => {
    expect(uiTestAppEnv("/tmp/run-1/ui-test-app-home", {})).toEqual({
      CFFIXED_USER_HOME: "/tmp/run-1/ui-test-app-home",
      NS_SHEEPSSL_DIR: "/tmp/run-1/ui-test-app-home/sheepssl",
      NS_CONSOLE_TRANSPORT: "sdl3",
    });
    expect(uiTestAppEnv("/tmp/run-1/ui-test-app-home", { NS_CONSOLE_TRANSPORT: "novnc" })).toEqual({
      CFFIXED_USER_HOME: "/tmp/run-1/ui-test-app-home",
      NS_SHEEPSSL_DIR: "/tmp/run-1/ui-test-app-home/sheepssl",
      NS_CONSOLE_TRANSPORT: "novnc",
    });
  });

  it("wdio.conf gives the app (and only the app) that home", async () => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "ui-app-home-"));
    const saved = { ...process.env };
    try {
      const probe = net.createServer();
      await new Promise<void>((resolve) => probe.listen(0, "127.0.0.1", resolve));
      const closedPort = (probe.address() as net.AddressInfo).port;
      await new Promise<void>((resolve) => probe.close(() => resolve()));
      Object.assign(process.env, {
        TAURI_WEBDRIVER_PORT: String(closedPort),
        NS_SILICONSHEEP_UI_TEST_BINARY: "/nonexistent/SheepStation",
        NS_SILICONSHEEP_UI_TEST_LIBRARY: path.join(root, "VMs"),
        NS_SILICONSHEEP_UI_TEST_ISO: path.join(root, "VMs"),
        NS_SILICONSHEEP_UI_TEST_PHASE: "ati-settings",
      });
      delete process.env[UI_TEST_APP_HOME_ENV];
      delete process.env.CFFIXED_USER_HOME;
      delete process.env.NS_CONSOLE_TRANSPORT;
      vi.resetModules();
      const { config } = await import("./wdio.conf.ts");
      const service = config.services?.[0] as [string, { env?: Record<string, string> }];
      const home = path.join(root, "ui-test-app-home");
      expect(service[1].env).toEqual({
        CFFIXED_USER_HOME: home,
        NS_SHEEPSSL_DIR: path.join(home, "sheepssl"),
        NS_CONSOLE_TRANSPORT: "sdl3",
      });
      expect(fs.existsSync(home)).toBe(false);                   // created only in onPrepare
      await (config.onPrepare as () => Promise<void>)();
      expect(fs.statSync(home).isDirectory()).toBe(true);
      expect(fs.existsSync(path.join(home, UI_TEST_APP_HOME_MARKER))).toBe(true);   // ours: cleanup may remove it
      expect(process.env.CFFIXED_USER_HOME).toBeUndefined();   // the runner itself is unaffected
    } finally {
      process.env = saved;
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("never marks an app home that already existed", async () => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "ui-app-home-pinned-"));
    const pinned = path.join(root, "someone-else");
    fs.mkdirSync(pinned);
    const saved = { ...process.env };
    try {
      const probe = net.createServer();
      await new Promise<void>((resolve) => probe.listen(0, "127.0.0.1", resolve));
      const closedPort = (probe.address() as net.AddressInfo).port;
      await new Promise<void>((resolve) => probe.close(() => resolve()));
      Object.assign(process.env, {
        TAURI_WEBDRIVER_PORT: String(closedPort),
        NS_SILICONSHEEP_UI_TEST_BINARY: "/nonexistent/SheepStation",
        NS_SILICONSHEEP_UI_TEST_LIBRARY: path.join(root, "VMs"),
        NS_SILICONSHEEP_UI_TEST_ISO: path.join(root, "VMs"),
        NS_SILICONSHEEP_UI_TEST_PHASE: "ati-settings",
        [UI_TEST_APP_HOME_ENV]: pinned,
      });
      vi.resetModules();
      const { config } = await import("./wdio.conf.ts");
      await (config.onPrepare as () => Promise<void>)();
      expect(fs.existsSync(path.join(pinned, UI_TEST_APP_HOME_MARKER))).toBe(false);
    } finally {
      process.env = saved;
      fs.rmSync(root, { recursive: true, force: true });
    }
  });
});
