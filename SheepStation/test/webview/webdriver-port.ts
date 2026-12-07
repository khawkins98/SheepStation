// Packaged-WebView WebDriver port selection and its fail-closed preflight (#3683).
//
// WHY (technical): the embedded driver (tauri-plugin-wdio-webdriver 1.2.0) binds
// TAURI_WEBDRIVER_PORT, which @wdio/tauri-service defaults to 4445. If the bind fails the plugin
// only logs and the app keeps running WITHOUT a driver, while the service's readiness poll of
// 127.0.0.1:<port>/status succeeds at once against whichever app does own the port, so the
// session is created in someone else's app. Plain terms: two WebView runs on one host used to
// drive one app between them, and each failed as if the product were broken.
//
// The Python runners and shell launchers claim a per-run port (SheepShaver/e2e/sse2e/ports.py
// webdriver_port()) and export TAURI_WEBDRIVER_PORT. This module reads it, and refuses to start
// when the port already answers before this run's app exists: whatever answers then cannot be ours.
//
// What the preflight does NOT establish: that nothing binds the port AFTER it runs (an older
// checkout or a hand-run wdio can still race in) or that the session's app is the one the service
// spawned. The claim makes that race unlikely, the preflight catches the standing case, and
// webdriver-identity.ts verifies the live session's app owns isolatedLibrary (#3698).
export const DEFAULT_WEBDRIVER_PORT = 4445;

export function webdriverPort(env: Record<string, string | undefined>): number {
  const raw = env.TAURI_WEBDRIVER_PORT;
  if (raw === undefined || raw === "") return DEFAULT_WEBDRIVER_PORT;
  const port = Number(raw);
  if (!Number.isInteger(port) || port < 1 || port > 65535) {
    throw new Error(`TAURI_WEBDRIVER_PORT must be a TCP port number, got ${JSON.stringify(raw)}`);
  }
  return port;
}

/** The refusal error type WDIO honours from a launcher hook (any other error is only logged). */
export type RefusalError = new (message: string) => Error;

/**
 * wdio.conf.ts's onPrepare body: throw `Refusal` (SevereServiceError in the config) when the port
 * already answers, so WDIO stops before the service spawns the app.
 */
export async function refuseForeignDriver(
  port: number, Refusal: RefusalError, probe?: StatusProbe,
): Promise<void> {
  const refusal = await foreignDriverRefusal(port, probe);
  if (refusal) throw new Refusal(refusal);
}

export type StatusProbe = (url: string) => Promise<{ ok: boolean }>;

const defaultProbe: StatusProbe = (url) => fetch(url, { signal: AbortSignal.timeout(1_000) });

/** Return a refusal message when `port` already answers /status, or null when it is free. */
export async function foreignDriverRefusal(
  port: number, probe: StatusProbe = defaultProbe,
): Promise<string | null> {
  try {
    await probe(`http://127.0.0.1:${port}/status`);
  } catch {
    return null; // refused / timed out: nothing is serving WebDriver there yet
  }
  return `FATAL-HARNESS: WebDriver port ${port} already answers /status before this run's app `
    + "started, so a session would attach to another app (#3683). Not a product result. "
    + "Let the owning run finish, or set TAURI_WEBDRIVER_PORT to a free port.";
}
