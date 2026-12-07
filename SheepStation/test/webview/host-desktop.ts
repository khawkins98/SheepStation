import { spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";

// Host desktop lock lookup for a hidden Console (#2501).
//
// WHY: a locked macOS desktop hides the SheepStation window, WebKit suspends its animation
// clock, and requireVisibleConsole times out. On its own that error cannot tell a host lock
// from a product bug (the window failing to show). The golden driver must score the first as
// UNMEASURED and the second as FAIL, so the spec names which one it saw.
//
// The ioreg parsing deliberately lives in ONE place, SheepShaver/tools/sheeplib/golden_path.py,
// which `sheep doctor` and the golden driver also read. A TypeScript copy could drift and begin
// treating an unpublished lock flag as "unlocked", which is the reading #2501 forbids.

export type DesktopLockState = "locked" | "unlocked" | "unknown";

export interface DesktopLock {
  state: DesktopLockState;
  detail: string;
}

type Runner = (command: string, args: string[], options: { cwd: string; encoding: "utf8"; timeout: number }) =>
  { status: number | null; stdout: string; stderr: string; error?: Error };

function sheepToolsDir(env: NodeJS.ProcessEnv): string {
  // The golden driver passes the path explicitly. Other runners launch wdio from SheepStation/.
  return env.NS_SHEEP_TOOLS_DIR ?? path.resolve(process.cwd(), "..", "SheepShaver", "tools");
}

/** Ask the shared probe. Any failure to get a well-formed answer is `unknown`, never `unlocked`. */
export function hostDesktopLock(env: NodeJS.ProcessEnv = process.env,
                                run: Runner = spawnSync as unknown as Runner): DesktopLock {
  const cwd = sheepToolsDir(env);
  const result = run("python3", ["-m", "sheeplib.golden_path", "desktop-lock"],
                     { cwd, encoding: "utf8", timeout: 15_000 });
  if (result.error || result.status !== 0) {
    return { state: "unknown", detail: `lock probe unavailable (${result.error?.message ?? `exit ${result.status}`})` };
  }
  try {
    const parsed = JSON.parse(result.stdout) as { state?: unknown; detail?: unknown };
    if (parsed.state === "locked" || parsed.state === "unlocked" || parsed.state === "unknown") {
      return { state: parsed.state, detail: String(parsed.detail ?? "") };
    }
  } catch {
    // Fall through: malformed output is not a measurement.
  }
  return { state: "unknown", detail: "lock probe returned no recognised state" };
}

export function hiddenConsoleMessage(lock: DesktopLock): string {
  const base = "Console is hidden: frame-pacing observation clock is unavailable";
  if (lock.state === "locked") {
    return `${base}; host desktop LOCKED (current-user console: ${lock.detail}). ` +
      "Nothing about the guest was measured -- unlock the desktop and rerun this stage.";
  }
  if (lock.state === "unlocked") {
    return `${base}; host desktop reported unlocked (${lock.detail}), so the window failed to become visible.`;
  }
  return `${base}; host desktop lock state UNKNOWN (${lock.detail}). ` +
    "A hidden Console without a measured lock is scored as a failure, not as a host condition.";
}

/**
 * Hand a measured-lock refusal to the golden driver. Only `locked` writes, and only when the
 * driver asked (file + nonce env), so a stray file can never reclassify another run's failure.
 */
export function recordHostRefusal(lock: DesktopLock, boundary: string,
                                  env: NodeJS.ProcessEnv = process.env): boolean {
  const file = env.NS_GOLDEN_HOST_REFUSAL_FILE;
  const nonce = env.NS_GOLDEN_HOST_REFUSAL_NONCE;
  if (lock.state !== "locked" || !file || !nonce) return false;
  fs.writeFileSync(file, JSON.stringify({ nonce, state: lock.state, detail: lock.detail, boundary }, null, 2));
  return true;
}
