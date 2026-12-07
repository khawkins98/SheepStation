import fs from "node:fs";
import path from "node:path";

/** Wait for both files from this request; a readable stale snapshot is not evidence. */
export async function waitForGuestUiSnapshot<T extends { nonce?: string }>(
  dumpDir: string,
  nonce: string,
  timeoutMs: number,
  pause: (ms: number) => Promise<unknown>,
): Promise<T> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const completion = JSON.parse(fs.readFileSync(path.join(dumpDir, "ns_ui.done"), "utf8"));
      if (completion.nonce === nonce) {
        const snapshot = JSON.parse(fs.readFileSync(path.join(dumpDir, "ns_ui.A.json"), "utf8")) as T;
        if (snapshot.nonce === nonce) return snapshot;
      }
    } catch {
      // Publication uses two files: a missing or mid-rename read is an ordinary poll.
      // Keep both nonce checks strict so extra time cannot admit another request's data.
    }
    await pause(50);
  }
  throw new Error(`Guest did not service UI snapshot ${nonce} within ${timeoutMs} ms`);
}
