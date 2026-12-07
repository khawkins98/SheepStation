import fs from "node:fs";
import path from "node:path";

/** Record only the observation's limit. A red runner may also have crashed or
 * failed elsewhere; this artifact never reclassifies that terminal outcome.
 */
export function recordConsoleHarnessRefusal(reason: "console-geometry" | "console-activity-theme", detail: string,
                                             artifacts: string, env: NodeJS.ProcessEnv = process.env) {
  if (typeof detail !== "string" || !detail.trim() || detail.length > 8192) throw new Error("Invalid Console refusal detail");
  let runIdentity: unknown = null;
  try { runIdentity = JSON.parse(fs.readFileSync(path.join(artifacts, "console-exact-run-identity.json"), "utf8")); }
  catch { /* Unknown identity stays explicit; never reconstruct it from log text. */ }
  const record = { schema: 1, observation: "UNMEASURED", state: "console-observer-refusal", reason, detail,
    phase: env.NS_SILICONSHEEP_UI_TEST_PHASE ?? null, runIdentity, writtenAt: Date.now(),
    terminalOutcome: "not classified by this artifact",
    limit: "The observer could not score this observation. This does not establish a product failure or clear a crash; the runner's terminal failure retains precedence." };
  fs.writeFileSync(path.join(artifacts, "console-harness-refusal.json"), JSON.stringify(record, null, 2));
  return `FATAL-HARNESS: Console observation unmeasured (${reason}): ${detail}`;
}
