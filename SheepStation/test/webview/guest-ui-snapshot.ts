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

interface FinderContext {
  nonce?: string;
  ticks?: number;
  frontWindowIndex?: number;
  windows?: Array<{
    index: number; title?: string; active?: boolean; visible?: boolean; suspect?: boolean;
    collapsed?: boolean; ptr?: string; isDialog?: boolean;
  }>;
}

/** Pair a qualified process receipt with its own front window. This cannot identify selection. */
export function finderContext(
  snapshot: FinderContext,
  qualified: boolean,
  parent: string,
  previous?: { nonce: string; ticks: number; ptr: string },
) {
  const { nonce, ticks } = snapshot;
  const win = snapshot.windows?.find(w => w.index === snapshot.frontWindowIndex);
  if (!qualified || !nonce || typeof ticks !== "number" || !Number.isInteger(ticks)
      || !win?.visible || !win.active || win.collapsed || win.isDialog || win.suspect
      || win.title !== parent || !win.ptr || !/^0x[0-9a-f]+$/i.test(win.ptr) || !Number(win.ptr)
      || (previous && (previous.ptr !== win.ptr || previous.nonce === nonce || previous.ticks > ticks))) {
    throw new Error(`Finder Open refused in ${parent}, observed ${win?.title} (${win?.ptr}), qualified=${qualified}`);
  }
  return { nonce, ticks, ptr: win.ptr };
}
