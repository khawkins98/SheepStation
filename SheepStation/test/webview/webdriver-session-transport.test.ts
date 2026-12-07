import http from "node:http";
import type { AddressInfo } from "node:net";
import { describe, expect, it } from "vitest";
import { remote } from "webdriverio";

// Regression test for #3287: on Node 26, webdriver@9.29.1 set a manual
// Content-Length header on POST requests while undici@6.28.0 appended a second
// one, producing "129, 129". Because Node 26's global dispatcher is wrapped in
// Dispatcher1Wrapper (not named "Agent"), webdriver forwarded it to undici's
// fetch(), and Node 26's built-in undici v8 rejected the malformed header with
// UND_ERR_INVALID_ARG ("invalid content-length header") before POST /session
// ever reached the embedded WebDriver server.

interface ObservedRequest {
  method: string;
  url: string;
  contentLength: string | undefined;
  bodyBytes: number;
}

describe("WebDriver HTTP transport (#3287)", () => {
  it("completes POST /session, POST command, GET, and DELETE over loopback with valid Content-Length", async () => {
    const observed: ObservedRequest[] = [];
    const server = http.createServer((req, res) => {
      const chunks: Buffer[] = [];
      req.on("data", (chunk: Buffer) => chunks.push(chunk));
      req.on("end", () => {
        const bodyBytes = Buffer.concat(chunks).length;
        const rawContentLength = req.headers["content-length"];
        observed.push({
          method: req.method ?? "",
          url: req.url ?? "",
          contentLength: Array.isArray(rawContentLength)
            ? rawContentLength.join(", ")
            : rawContentLength,
          bodyBytes,
        });

        const sendJson = (status: number, payload: unknown) => {
          res.writeHead(status, { "Content-Type": "application/json" });
          res.end(JSON.stringify(payload));
        };

        if (req.method === "POST" && req.url === "/session") {
          sendJson(200, {
            value: {
              sessionId: "mock-session-3287",
              capabilities: { browserName: "tauri" },
            },
          });
        } else if (req.method === "GET" && req.url === "/session/mock-session-3287/window") {
          sendJson(200, { value: "main" });
        } else if (req.method === "GET" && req.url === "/session/mock-session-3287/title") {
          sendJson(200, { value: "SheepStation" });
        } else if (req.method === "POST" && req.url === "/session/mock-session-3287/execute/sync") {
          sendJson(200, { value: "transport-ok" });
        } else if (req.method === "DELETE" && req.url === "/session/mock-session-3287") {
          sendJson(200, { value: null });
        } else {
          sendJson(404, { value: { error: "unknown command", message: `${req.method} ${req.url}` } });
        }
      });
    });

    await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
    const { port } = server.address() as AddressInfo;

    try {
      const client = await remote({
        protocol: "http",
        hostname: "127.0.0.1",
        port,
        path: "/",
        logLevel: "silent",
        connectionRetryCount: 0,
        capabilities: { browserName: "tauri" },
      });
      try {
        expect(client.sessionId).toBe("mock-session-3287");
        expect(await client.getTitle()).toBe("SheepStation");
        expect(await client.execute(() => "transport-ok")).toBe("transport-ok");
      } finally {
        await client.deleteSession();
      }
    } finally {
      await new Promise<void>((resolve, reject) =>
        server.close((err) => (err ? reject(err) : resolve())),
      );
    }

    const posts = observed.filter((r) => r.method === "POST");
    expect(posts.map((r) => r.url)).toEqual([
      "/session",
      "/session/mock-session-3287/execute/sync",
    ]);
    for (const post of posts) {
      expect(post.bodyBytes).toBeGreaterThan(0);
      expect(post.contentLength).toMatch(/^\d+$/);
      expect(Number(post.contentLength)).toBe(post.bodyBytes);
    }
    expect(observed.some((r) => r.method === "DELETE" && r.url === "/session/mock-session-3287")).toBe(true);
  });
});
