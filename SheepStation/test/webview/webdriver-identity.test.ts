import { describe, expect, it } from "vitest";
import fs from "node:fs";
import http from "node:http";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import {
  IDENTITY_HOOK_MODULE_PATH,
  verifySessionIdentity,
  verifySessionIdentityFromEnv,
  type SessionBrowser,
} from "./webdriver-identity.ts";

function makeScratchDir(prefix: string): string {
  return fs.mkdtempSync(path.join(os.tmpdir(), prefix));
}

function makeFakeBrowser(
  probeImpl: () => Promise<unknown> | unknown,
): SessionBrowser {
  return {
    execute: async <T>(script: () => Promise<T> | T) => {
      void script;
      return (await probeImpl()) as T;
    },
  };
}

describe("WebDriver app identity verification (#3698)", () => {
  it("passes when canonicalized library paths match across symlinks (macOS /tmp vs /private/tmp)", async () => {
    const root = makeScratchDir("wdio-identity-match-");
    try {
      const realLibrary = path.join(root, "real-vms");
      const symlinkLibrary = path.join(root, "link-vms");
      fs.mkdirSync(realLibrary, { recursive: true });
      fs.symlinkSync(realLibrary, symlinkLibrary);

      const result = await verifySessionIdentity({
        browser: makeFakeBrowser(async () => ({
          status: "ok",
          identity: { library: realLibrary, pid: 4242 },
        })),
        expectedLibrary: symlinkLibrary,
        port: 4460,
      });

      expect(result).toEqual({
        expectedCanonical: fs.realpathSync(realLibrary),
        reportedCanonical: fs.realpathSync(realLibrary),
        pid: 4242,
      });
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("also accepts browser.tauri.execute when browser.execute is absent", async () => {
    const root = makeScratchDir("wdio-identity-tauri-exec-");
    try {
      const lib = path.join(root, "VMs");
      fs.mkdirSync(lib, { recursive: true });
      const browser: SessionBrowser = {
        tauri: {
          execute: async <T>() => ({
            status: "ok",
            identity: { library: fs.realpathSync(lib), pid: 777 },
          }) as T,
        },
      };
      const result = await verifySessionIdentity({
        browser,
        expectedLibrary: lib,
        port: 4451,
      });
      expect(result.pid).toBe(777);
      expect(result.reportedCanonical).toBe(fs.realpathSync(lib));
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("refuses with FATAL-HARNESS including expected, reported, and pid on library mismatch", async () => {
    const root = makeScratchDir("wdio-identity-mismatch-");
    try {
      const ours = path.join(root, "ours");
      const theirs = path.join(root, "theirs");
      fs.mkdirSync(ours, { recursive: true });
      fs.mkdirSync(theirs, { recursive: true });

      const err = await verifySessionIdentity({
        browser: makeFakeBrowser(async () => ({
          status: "ok",
          identity: { library: theirs, pid: 98765 },
        })),
        expectedLibrary: ours,
        port: 4455,
      }).then(() => null, (e: unknown) => e as Error);

      expect(err).toBeInstanceOf(Error);
      expect(err!.message).toContain("FATAL-HARNESS:");
      expect(err!.message).toContain("port 4455");
      expect(err!.message).toContain("pid=98765");
      expect(err!.message).toContain(fs.realpathSync(theirs));
      expect(err!.message).toContain(fs.realpathSync(ours));
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("fails closed when the reported library cannot be resolved on disk", async () => {
    const root = makeScratchDir("wdio-identity-unresolvable-");
    try {
      const ours = path.join(root, "ours");
      const missingTheirs = path.join(root, "missing-theirs");
      fs.mkdirSync(ours, { recursive: true });

      await expect(
        verifySessionIdentity({
          browser: makeFakeBrowser(async () => ({
            status: "ok",
            identity: { library: missingTheirs, pid: 555 },
          })),
          expectedLibrary: ours,
          port: 4452,
        }),
      ).rejects.toThrow(
        new RegExp(`FATAL-HARNESS:.*unresolvable library.*pid=555`),
      );
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("fails closed immediately when ui_acceptance_identity command is missing or rejects", async () => {
    const root = makeScratchDir("wdio-identity-cmd-err-");
    try {
      const ours = path.join(root, "ours");
      fs.mkdirSync(ours, { recursive: true });
      let calls = 0;

      await expect(
        verifySessionIdentity({
          browser: makeFakeBrowser(async () => {
            calls += 1;
            return {
              status: "command-error",
              message: "Command ui_acceptance_identity not found",
            };
          }),
          expectedLibrary: ours,
          port: 4445,
          timeoutMs: 10_000,
          intervalMs: 10,
        }),
      ).rejects.toThrow(/FATAL-HARNESS:.*rejected ui_acceptance_identity.*not found/);
      expect(calls).toBe(1);
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("waits briefly for Tauri globals to attach and passes once ready", async () => {
    const root = makeScratchDir("wdio-identity-attach-");
    try {
      const ours = path.join(root, "ours");
      fs.mkdirSync(ours, { recursive: true });
      let attempt = 0;
      let fakeTime = 0;

      const result = await verifySessionIdentity({
        browser: makeFakeBrowser(async () => {
          attempt += 1;
          if (attempt < 3) return { status: "no-tauri" };
          return {
            status: "ok",
            identity: { library: fs.realpathSync(ours), pid: 31415 },
          };
        }),
        expectedLibrary: ours,
        port: 4453,
        timeoutMs: 1000,
        intervalMs: 50,
        sleep: async (ms) => {
          fakeTime += ms;
        },
        now: () => fakeTime,
      });

      expect(attempt).toBe(3);
      expect(result.pid).toBe(31415);
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("fails closed with FATAL-HARNESS on timeout when Tauri globals never attach or execute keeps failing", async () => {
    const root = makeScratchDir("wdio-identity-timeout-");
    try {
      const ours = path.join(root, "ours");
      fs.mkdirSync(ours, { recursive: true });
      let fakeTime = 0;

      await expect(
        verifySessionIdentity({
          browser: makeFakeBrowser(async () => ({ status: "no-tauri" })),
          expectedLibrary: ours,
          port: 4454,
          timeoutMs: 200,
          intervalMs: 50,
          sleep: async (ms) => {
            fakeTime += ms;
          },
          now: () => fakeTime,
        }),
      ).rejects.toThrow(/FATAL-HARNESS:.*timed out.*4454/);

      fakeTime = 0;
      await expect(
        verifySessionIdentity({
          browser: makeFakeBrowser(async () => {
            throw new Error("no such window");
          }),
          expectedLibrary: ours,
          port: 4454,
          timeoutMs: 150,
          intervalMs: 50,
          sleep: async (ms) => {
            fakeTime += ms;
          },
          now: () => fakeTime,
        }),
      ).rejects.toThrow(/FATAL-HARNESS:.*timed out.*no such window/);
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("fails closed on missing expected library, missing browser, or malformed payload", async () => {
    const root = makeScratchDir("wdio-identity-malformed-");
    try {
      const ours = path.join(root, "ours");
      fs.mkdirSync(ours, { recursive: true });

      await expect(
        verifySessionIdentityFromEnv({ TAURI_WEBDRIVER_PORT: "4450" }),
      ).rejects.toThrow(/FATAL-HARNESS:.*NS_SILICONSHEEP_UI_TEST_LIBRARY/);

      await expect(
        verifySessionIdentity({
          browser: undefined,
          expectedLibrary: ours,
          port: 4450,
        }),
      ).rejects.toThrow(/FATAL-HARNESS:.*no browser object/);

      for (const bad of [null, {}, { library: "", pid: 1 }, { library: ours, pid: 0 }, { library: ours, pid: 1.5 }]) {
        await expect(
          verifySessionIdentity({
            browser: makeFakeBrowser(async () => ({ status: "ok", identity: bad })),
            expectedLibrary: ours,
            port: 4450,
          }),
        ).rejects.toThrow(/FATAL-HARNESS:.*ui_acceptance_identity/);
      }
    } finally {
      fs.rmSync(root, { recursive: true, force: true });
    }
  });

  it("wdio.conf wires webdriver-identity.ts into mochaOpts.require", () => {
    const conf = fs.readFileSync(new URL("./wdio.conf.ts", import.meta.url), "utf8");
    expect(conf).toContain("IDENTITY_HOOK_MODULE_PATH");
    expect(conf).toMatch(/require:\s*\[IDENTITY_HOOK_MODULE_PATH\]/);
    expect(fs.existsSync(IDENTITY_HOOK_MODULE_PATH)).toBe(true);
  });
});

describe("WDIO v9 rootHooks abort behaviour (#3698, behavioural)", () => {
  it("aborts with nonzero exit and skips all spec hooks/tests on mismatch, and passes on canonical match", async () => {
    const root = makeScratchDir("wdio-identity-wdio-");
    const appRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
    const expectedReal = path.join(root, "expected-real");
    const expectedLink = path.join(root, "expected-link");
    const foreignDir = path.join(root, "foreign");
    fs.mkdirSync(expectedReal, { recursive: true });
    fs.mkdirSync(foreignDir, { recursive: true });
    fs.symlinkSync(expectedReal, expectedLink);

    let reportedDir = foreignDir;
    const markerFile = path.join(root, "spec-executed.marker");
    const specFile = path.join(root, "probe.spec.ts");
    const confFile = path.join(root, "wdio.probe.conf.ts");

    fs.writeFileSync(
      specFile,
      [
        'import fs from "node:fs";',
        'describe("probe", () => {',
        `  before(() => { fs.appendFileSync(${JSON.stringify(markerFile)}, "before\\n"); });`,
        `  it("should not run on mismatch", () => { fs.appendFileSync(${JSON.stringify(markerFile)}, "it\\n"); });`,
        "});",
      ].join("\n"),
    );

    fs.writeFileSync(
      confFile,
      [
        "export const config = {",
        '  runner: "local",',
        `  specs: [${JSON.stringify(specFile)}],`,
        "  maxInstances: 1,",
        '  hostname: "127.0.0.1",',
        '  port: Number(process.env.TAURI_WEBDRIVER_PORT),',
        '  path: "/",',
        '  capabilities: [{ browserName: "tauri" }],',
        '  logLevel: "warn",',
        '  framework: "mocha",',
        '  reporters: ["spec"],',
        "  mochaOpts: {",
        '    ui: "bdd",',
        "    timeout: 10000,",
        `    require: [${JSON.stringify(IDENTITY_HOOK_MODULE_PATH)}],`,
        "  },",
        "};",
      ].join("\n"),
    );

    const server = http.createServer((req, res) => {
      const send = (status: number, body: unknown) => {
        res.writeHead(status, { "Content-Type": "application/json", Connection: "close" });
        res.end(JSON.stringify(body));
      };
      if (req.method === "GET" && req.url === "/status") return send(200, { value: { ready: true } });
      if (req.method === "POST" && req.url === "/session") {
        return send(200, { value: { sessionId: "s-3698", capabilities: { browserName: "tauri" } } });
      }
      if (req.method === "GET" && req.url === "/session/s-3698/window") return send(200, { value: "main" });
      if (req.method === "GET" && req.url === "/session/s-3698/window/handles") return send(200, { value: ["main"] });
      if (req.method === "POST" && req.url === "/session/s-3698/execute/sync") {
        return send(200, {
          value: { status: "ok", identity: { library: reportedDir, pid: 54321 } },
        });
      }
      if (req.method === "DELETE" && req.url === "/session/s-3698") return send(200, { value: null });
      return send(404, { value: { error: "unknown", message: `${req.method} ${req.url}` } });
    });

    await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
    const port = (server.address() as net.AddressInfo).port;

    const runWdio = async () => {
      const child = spawn("./node_modules/.bin/wdio", ["run", confFile], {
        cwd: appRoot,
        env: {
          ...process.env,
          TAURI_WEBDRIVER_PORT: String(port),
          NS_SILICONSHEEP_UI_TEST_LIBRARY: expectedLink,
        },
        stdio: ["ignore", "pipe", "pipe"],
      });
      let stdout = "";
      let stderr = "";
      child.stdout.on("data", (chunk: Buffer) => { stdout += chunk.toString("utf8"); });
      child.stderr.on("data", (chunk: Buffer) => { stderr += chunk.toString("utf8"); });
      const exitCode = await new Promise<number | null>((resolve) => {
        // 45 s, not 15 s: this spawns a real `wdio` CLI (cold TS transpile + module load). On the
        // shared Linux CI runner one spawn took >15 s and the test read the timeout's -1 as a
        // wrong exit code (#3715 CI). The bound only stops a hung child; it asserts nothing.
        const timer = setTimeout(() => { child.kill("SIGKILL"); resolve(-1); }, 45_000);
        child.on("close", (code) => { clearTimeout(timer); resolve(code); });
      });
      return { exitCode, stdout, stderr };
    };

    try {
      // Negative control: mismatched library aborts before any spec hook or test runs.
      reportedDir = foreignDir;
      const mismatch = await runWdio();
      expect(mismatch.exitCode).toBe(1);
      expect(mismatch.stdout + mismatch.stderr).toContain("FATAL-HARNESS:");
      expect(mismatch.stdout + mismatch.stderr).toContain("pid=54321");
      expect(fs.existsSync(markerFile)).toBe(false);

      // Positive control: canonical match (real dir vs symlink) proceeds into the spec.
      reportedDir = expectedReal;
      const match = await runWdio();
      expect(match.exitCode).toBe(0);
      expect(fs.readFileSync(markerFile, "utf8")).toBe("before\nit\n");
    } finally {
      server.closeAllConnections();
      await new Promise<void>((resolve) => server.close(() => resolve()));
      fs.rmSync(root, { recursive: true, force: true });
    }
  }, 120_000);   // two wdio spawns, each bounded at 45 s above
});
