import { describe, expect, it, vi } from "vitest";
import fs from "node:fs";
import http from "node:http";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { SevereServiceError } from "webdriverio";
import {
  DEFAULT_WEBDRIVER_PORT, foreignDriverRefusal, refuseForeignDriver, webdriverPort,
} from "./webdriver-port.ts";

describe("WebDriver port selection (#3683)", () => {
  it("uses the claimed TAURI_WEBDRIVER_PORT", () => {
    expect(webdriverPort({ TAURI_WEBDRIVER_PORT: "4467" })).toBe(4467);
  });

  it("falls back to the service default only when no port was claimed", () => {
    expect(webdriverPort({})).toBe(DEFAULT_WEBDRIVER_PORT);
    expect(webdriverPort({ TAURI_WEBDRIVER_PORT: "" })).toBe(DEFAULT_WEBDRIVER_PORT);
  });

  it.each(["abc", "0", "70000", "44.5"])("refuses a malformed port %j", raw => {
    expect(() => webdriverPort({ TAURI_WEBDRIVER_PORT: raw })).toThrow(/TAURI_WEBDRIVER_PORT/);
  });

  it("wdio.conf hands the claimed port to the service and runs the preflight", () => {
    const conf = fs.readFileSync(new URL("./wdio.conf.ts", import.meta.url), "utf8");
    expect(conf).toMatch(/embeddedPort:\s*driverPort/);
    expect(conf).toContain("refuseForeignDriver(driverPort, SevereServiceError)");
  });

  it("refuseForeignDriver throws the given refusal type only when the port answers", async () => {
    await expect(refuseForeignDriver(4445, SevereServiceError, async () => ({ ok: true })))
      .rejects.toBeInstanceOf(SevereServiceError);
    await expect(refuseForeignDriver(4445, SevereServiceError, async () => { throw new Error("refused"); }))
      .resolves.toBeUndefined();
  });
});

describe("foreign WebDriver preflight (#3683)", () => {
  it("passes when nothing answers", async () => {
    expect(await foreignDriverRefusal(4999, async () => { throw new Error("ECONNREFUSED"); })).toBeNull();
  });

  it("refuses when any server answers, ready or not", async () => {
    expect(await foreignDriverRefusal(4445, async () => ({ ok: true }))).toMatch(/FATAL-HARNESS.*4445/);
    expect(await foreignDriverRefusal(4445, async () => ({ ok: false }))).toMatch(/FATAL-HARNESS/);
  });

  it("probes a real loopback listener and a free port", async () => {
    const sockets = new Set<net.Socket>();
    const server = net.createServer(socket => {
      sockets.add(socket);
      socket.end("HTTP/1.1 200 OK\r\ncontent-type: application/json\r\ncontent-length: 2\r\nconnection: close\r\n\r\n{}");
      socket.destroySoon();
    });
    await new Promise<void>(resolve => server.listen(0, "127.0.0.1", resolve));
    const port = (server.address() as net.AddressInfo).port;
    try {
      expect(await foreignDriverRefusal(port)).toMatch(/FATAL-HARNESS/);
    } finally {
      for (const socket of sockets) socket.destroy();
      await new Promise<void>(resolve => server.close(() => resolve()));
    }
    expect(await foreignDriverRefusal(port)).toBeNull();
  });
});

describe("wdio.conf onPrepare refusal (#3683, behavioural)", () => {
  it("throws SevereServiceError before any app starts when the port already answers", async () => {
    const server = http.createServer((_req, res) => { res.setHeader("connection", "close"); res.end("{}"); });
    await new Promise<void>(resolve => server.listen(0, "127.0.0.1", resolve));
    const port = (server.address() as net.AddressInfo).port;
    const saved = { ...process.env };
    // A real temp parent: since #3712 a passing onPrepare also creates the app home beside it.
    const root = fs.mkdtempSync(path.join(os.tmpdir(), "wdio-port-"));
    try {
      Object.assign(process.env, {
        NS_SILICONSHEEP_UI_TEST_BINARY: "/nonexistent/SheepStation",
        NS_SILICONSHEEP_UI_TEST_LIBRARY: path.join(root, "VMs"),
        NS_SILICONSHEEP_UI_TEST_ISO: path.join(root, "VMs"),
        NS_SILICONSHEEP_UI_TEST_PHASE: "ati-settings",
        TAURI_WEBDRIVER_PORT: String(port),
      });
      vi.resetModules();
      const { config } = await import("./wdio.conf.ts");
      const service = config.services?.[0] as [string, { embeddedPort?: number }];
      expect(service[1].embeddedPort).toBe(port);
      const onPrepare = config.onPrepare as () => Promise<void>;
      const refusal = await onPrepare().then(() => null, (error: unknown) => error);
      expect(refusal).toBeInstanceOf(SevereServiceError);
      expect(String((refusal as Error).message)).toMatch(new RegExp(`FATAL-HARNESS: WebDriver port ${port}`));
      server.closeAllConnections();
      await new Promise<void>(resolve => server.close(() => resolve()));
      await expect(onPrepare()).resolves.toBeUndefined();
    } finally {
      process.env = saved;
      fs.rmSync(root, { recursive: true, force: true });
      if (server.listening) {
        server.closeAllConnections();
        await new Promise<void>(resolve => server.close(() => resolve()));
      }
    }
  });
});
