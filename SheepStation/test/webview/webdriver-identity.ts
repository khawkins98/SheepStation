// Post-session WebDriver app identity verification (#3698).
//
// WHY (technical): #3697 gave Python-launched WebView runs per-run ports (4450-4499) and added an
// onPrepare preflight that refuses a port already serving /status. That leaves a TOCTOU window:
// another process (an older checkout, a hand-run wdio, or a second non-claimer pinning the same
// port) can bind the port AFTER onPrepare checks it and BEFORE our spawned app binds it.
// tauri-plugin-wdio-webdriver then only logs the bind failure and keeps running without a driver,
// while @wdio/tauri-service's readiness poll succeeds against the foreign listener and creates a
// session against the wrong app.
//
// HOW: after the WebDriver session starts (and after @wdio/tauri-service's before() sets up the
// window), query the `ui_acceptance_identity` command inside the WebView, canonicalize both the
// expected NS_SILICONSHEEP_UI_TEST_LIBRARY and the reported library path via realpathSync (handling
// macOS /var -> /private/var and /tmp -> /private/tmp symlinks), and fail closed with
// FATAL-HARNESS before any spec hook or test executes if the paths differ, the command fails or is
// missing (e.g. production build or non-acceptance launch), or Tauri globals do not attach.
//
// WHY Mocha rootHooks.beforeAll instead of WDIO config.before: in WDIO v9 (@wdio/runner +
// @wdio/utils executeHooksWithArgs), errors thrown or rejected from config.before are caught,
// logged, and resolved without failing or aborting the run, so specs still execute and exit 0.
// Mocha's root beforeAll runs before any spec describe/before/it, skips all suites on throw, tears
// down the WebDriver session cleanly, reports FATAL-HARNESS, and exits nonzero.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { webdriverPort } from "./webdriver-port.ts";

export const DEFAULT_IDENTITY_TIMEOUT_MS = 15_000;
export const DEFAULT_IDENTITY_INTERVAL_MS = 100;

export interface UiAcceptanceIdentity {
  library: string;
  pid: number;
}

export type IdentityProbeResult =
  | { status: "ok"; identity: unknown }
  | { status: "no-tauri" }
  | { status: "command-error"; message: string };

export interface SessionBrowser {
  execute?: <T>(script: () => Promise<T> | T) => Promise<T>;
  tauri?: {
    execute?: <T>(
      script: (tauri: { core?: { invoke?: (command: string) => Promise<unknown> } }) => Promise<T> | T,
    ) => Promise<T>;
  };
}

export interface VerifySessionIdentityInput {
  browser: SessionBrowser | undefined;
  expectedLibrary: string;
  port: number;
  timeoutMs?: number;
  intervalMs?: number;
  realpath?: (target: string) => string;
  sleep?: (ms: number) => Promise<void>;
  now?: () => number;
}

export interface VerifiedSessionIdentity {
  expectedCanonical: string;
  reportedCanonical: string;
  pid: number;
}

export interface VerifyFromEnvOptions {
  timeoutMs?: number;
  intervalMs?: number;
  realpath?: (target: string) => string;
  sleep?: (ms: number) => Promise<void>;
  now?: () => number;
}

const defaultSleep = (ms: number): Promise<void> =>
  new Promise((resolve) => setTimeout(resolve, ms));

function resolveCanonicalPath(
  target: string,
  realpath: (p: string) => string,
): { ok: true; canonical: string } | { ok: false; error: string } {
  try {
    return { ok: true, canonical: realpath(target) };
  } catch (error) {
    return {
      ok: false,
      error: error instanceof Error ? error.message : String(error),
    };
  }
}

function parseIdentityPayload(
  raw: unknown,
  port: number,
  expectedCanonical: string,
): UiAcceptanceIdentity {
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) {
    throw new Error(
      `FATAL-HARNESS: WebDriver session on port ${port} returned invalid ui_acceptance_identity `
        + `(${JSON.stringify(raw)}); expected library=${expectedCanonical}. Not a product result.`,
    );
  }
  const record = raw as Record<string, unknown>;
  const library = record.library;
  const pid = record.pid;
  if (
    typeof library !== "string"
    || library.trim() === ""
    || typeof pid !== "number"
    || !Number.isInteger(pid)
    || pid <= 0
  ) {
    throw new Error(
      `FATAL-HARNESS: WebDriver session on port ${port} returned incomplete ui_acceptance_identity `
        + `(${JSON.stringify(raw)}); expected library=${expectedCanonical}. Not a product result.`,
    );
  }
  return { library, pid };
}

function formatPathAnnotation(raw: string, canonical: string): string {
  return raw === canonical ? canonical : `${canonical} (raw: ${raw})`;
}

async function invokeIdentityProbe(browser: SessionBrowser): Promise<IdentityProbeResult> {
  if (typeof browser.execute === "function") {
    return await browser.execute(async () => {
      const w = window as unknown as {
        __TAURI_INTERNALS__?: { invoke?: (command: string) => Promise<unknown> };
        __TAURI__?: { core?: { invoke?: (command: string) => Promise<unknown> } };
      };
      const invoke = w.__TAURI_INTERNALS__?.invoke ?? w.__TAURI__?.core?.invoke;
      if (typeof invoke !== "function") {
        return { status: "no-tauri" as const };
      }
      try {
        const identity = await invoke("ui_acceptance_identity");
        return { status: "ok" as const, identity };
      } catch (error) {
        return {
          status: "command-error" as const,
          message: error instanceof Error ? error.message : String(error),
        };
      }
    });
  }
  if (typeof browser.tauri?.execute === "function") {
    return await browser.tauri.execute(async ({ core }) => {
      const invoke = core?.invoke;
      if (typeof invoke !== "function") {
        return { status: "no-tauri" as const };
      }
      try {
        const identity = await invoke("ui_acceptance_identity");
        return { status: "ok" as const, identity };
      } catch (error) {
        return {
          status: "command-error" as const,
          message: error instanceof Error ? error.message : String(error),
        };
      }
    });
  }
  throw new Error(
    "FATAL-HARNESS: WebDriver browser object has neither execute() nor tauri.execute(); "
      + "cannot verify app identity (#3698). Not a product result.",
  );
}

/**
 * Verify that the live WebDriver session's Tauri app owns `expectedLibrary`, failing closed with
 * `FATAL-HARNESS` on timeout, missing/failing command, unresolvable path, or library mismatch.
 */
export async function verifySessionIdentity({
  browser,
  expectedLibrary,
  port,
  timeoutMs = DEFAULT_IDENTITY_TIMEOUT_MS,
  intervalMs = DEFAULT_IDENTITY_INTERVAL_MS,
  realpath = fs.realpathSync,
  sleep = defaultSleep,
  now = Date.now,
}: VerifySessionIdentityInput): Promise<VerifiedSessionIdentity> {
  if (!expectedLibrary || expectedLibrary.trim() === "") {
    throw new Error(
      `FATAL-HARNESS: NS_SILICONSHEEP_UI_TEST_LIBRARY is missing or empty on WebDriver port ${port}; `
        + "cannot verify app identity (#3698). Not a product result.",
    );
  }
  const expectedResolved = resolveCanonicalPath(expectedLibrary, realpath);
  if (!expectedResolved.ok) {
    throw new Error(
      `FATAL-HARNESS: expected isolated library "${expectedLibrary}" is not resolvable on disk `
        + `on WebDriver port ${port}: ${expectedResolved.error}. Not a product result.`,
    );
  }
  const expectedCanonical = expectedResolved.canonical;

  if (!browser) {
    throw new Error(
      `FATAL-HARNESS: WebDriver session on port ${port} has no browser object; `
        + `expected library=${expectedCanonical}. Not a product result.`,
    );
  }

  const deadline = now() + timeoutMs;
  let lastReason = "Tauri globals did not attach";
  for (;;) {
    let probe: unknown;
    try {
      probe = await invokeIdentityProbe(browser);
    } catch (error) {
      const message = error instanceof Error ? error.message : String(error);
      if (message.startsWith("FATAL-HARNESS:")) {
        throw error;
      }
      lastReason = `browser execution failed: ${message}`;
      probe = null;
    }

    if (probe && typeof probe === "object" && "status" in probe) {
      const typed = probe as IdentityProbeResult;
      if (typed.status === "ok") {
        const identity = parseIdentityPayload(typed.identity, port, expectedCanonical);
        const reportedResolved = resolveCanonicalPath(identity.library, realpath);
        if (!reportedResolved.ok) {
          throw new Error(
            `FATAL-HARNESS: WebDriver session on port ${port} reported unresolvable library `
              + `"${identity.library}" (pid=${identity.pid}, expected=${formatPathAnnotation(expectedLibrary, expectedCanonical)}): `
              + `${reportedResolved.error}. Not a product result.`,
          );
        }
        const reportedCanonical = reportedResolved.canonical;
        if (reportedCanonical !== expectedCanonical) {
          throw new Error(
            `FATAL-HARNESS: WebDriver session on port ${port} belongs to another app instance `
              + `(pid=${identity.pid}, reported=${formatPathAnnotation(identity.library, reportedCanonical)}, `
              + `expected=${formatPathAnnotation(expectedLibrary, expectedCanonical)}). `
              + "Not a product result; refusing before any spec executes (#3698).",
          );
        }
        return {
          expectedCanonical,
          reportedCanonical,
          pid: identity.pid,
        };
      }
      if (typed.status === "command-error") {
        throw new Error(
          `FATAL-HARNESS: WebDriver session on port ${port} rejected ui_acceptance_identity `
            + `(${typed.message}); expected=${formatPathAnnotation(expectedLibrary, expectedCanonical)}. `
            + "The connected app may be a production build, launched without --ui-acceptance --library, "
            + "or another checkout (#3698). Not a product result.",
        );
      }
      if (typed.status === "no-tauri") {
        lastReason = "window.__TAURI_INTERNALS__ / __TAURI__.core.invoke unavailable";
      } else {
        throw new Error(
          `FATAL-HARNESS: WebDriver session on port ${port} returned unexpected identity probe `
            + `status (${JSON.stringify(probe)}); expected=${expectedCanonical}. Not a product result.`,
        );
      }
    } else if (probe !== null) {
      throw new Error(
        `FATAL-HARNESS: WebDriver session on port ${port} returned unexpected identity probe `
          + `payload (${JSON.stringify(probe)}); expected=${expectedCanonical}. Not a product result.`,
      );
    }

    if (now() >= deadline) {
      throw new Error(
        `FATAL-HARNESS: timed out after ${timeoutMs}ms verifying app identity on WebDriver port `
          + `${port} (${lastReason}); expected=${formatPathAnnotation(expectedLibrary, expectedCanonical)}. `
          + "Not a product result.",
      );
    }
    await sleep(intervalMs);
  }
}

export async function verifySessionIdentityFromEnv(
  env: Record<string, string | undefined> = process.env,
  browserOverride?: SessionBrowser,
  options: VerifyFromEnvOptions = {},
): Promise<VerifiedSessionIdentity> {
  let port: number;
  try {
    port = webdriverPort(env);
  } catch (error) {
    throw new Error(
      `FATAL-HARNESS: ${error instanceof Error ? error.message : String(error)}`,
    );
  }
  const expectedLibrary = env.NS_SILICONSHEEP_UI_TEST_LIBRARY ?? "";
  let browser = browserOverride ?? (globalThis as { browser?: SessionBrowser }).browser;
  if (!browser) {
    try {
      const globals = await import("@wdio/globals");
      browser = globals.browser as SessionBrowser | undefined;
    } catch {
      browser = undefined;
    }
  }
  return verifySessionIdentity({
    browser,
    expectedLibrary,
    port,
    ...options,
  });
}

/** Absolute path used by wdio.conf.ts `mochaOpts.require` regardless of cwd. */
export const IDENTITY_HOOK_MODULE_PATH = path.resolve(fileURLToPath(import.meta.url));

/** Mocha root hook plugin: executes before any spec suite, before(), or it(). */
export const mochaHooks = {
  async beforeAll(): Promise<void> {
    await verifySessionIdentityFromEnv();
  },
};
