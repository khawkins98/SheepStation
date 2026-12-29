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
  if (qualified !== true) throw new FinderRefusal("unqualified-owner");
  if (typeof nonce !== "string" || !nonce || typeof ticks !== "number" || !Number.isSafeInteger(ticks) || ticks < 0
      || !Number.isInteger(snapshot.frontWindowIndex) || win?.visible !== true || win.active !== true
      || win.collapsed || win.isDialog || win.suspect || win.title !== parent
      || typeof win.ptr !== "string" || !/^0x[0-9a-f]{1,8}$/i.test(win.ptr) || !Number(win.ptr)) {
    throw new FinderRefusal("invalid-parent");
  }
  if (previous) {
    if (previous.nonce === nonce) throw new FinderRefusal("stale-nonce");
    if (previous.ticks > ticks) throw new FinderRefusal("stale-ticks");
    if (previous.ptr !== win.ptr) throw new FinderRefusal("replaced-parent");
  }
  return { nonce, ticks, ptr: win.ptr };
}

class FinderRefusal extends Error {
  constructor(readonly reason: string) {
    super(`Finder Open refused: ${reason}`);
  }
}

type Observation = { snapshot: FinderContext; qualified: boolean };
type Context = ReturnType<typeof finderContext>;

async function guardedInput(
  parent: string, { snapshot, qualified }: Observation, previous: Context | undefined,
  send: () => Promise<unknown>,
) {
  const context = finderContext(snapshot, qualified, parent, previous);
  await send();
  return context;
}

// Replay only the current boundary with a counting sink. A broken guard must
// fail the comparison without ever forwarding the injected action to the guest.
async function requireRefusal(parent: string, sample: Observation, previous: Context | undefined, reason: string) {
  let inputs = 0;
  try {
    await guardedInput(parent, sample, previous, async () => { inputs++; });
  } catch (error) {
    if (!(error instanceof FinderRefusal) || error.reason !== reason || inputs !== 0) throw error;
    return { before: previous ? "open" : "selection", reason: error.reason, inputs };
  }
  throw new Error(`Finder guard admitted ${reason} (${inputs} input calls)`);
}

export type FinderTarget = "Exchange" | "optical" | "Software Center" | "Firefox";

export async function guardedFinderOpen(
  target: FinderTarget, read: () => Promise<Observation>,
  select: () => Promise<unknown>, open: () => Promise<unknown>,
) {
  const parent = target === "Exchange" || target === "optical" ? "Desktop" : "UnClassic";
  const before = await read();
  const owner = await requireRefusal(parent, { ...before, qualified: false }, undefined, "unqualified-owner");
  const previous = await guardedInput(parent, before, undefined, select);
  const after = await read();
  // Only mutate copies. Validate the real response first so a natural refusal
  // is never counted as a successful negative control.
  finderContext(after.snapshot, after.qualified, parent, previous);
  const stale = await requireRefusal(parent, {
    ...after, snapshot: { ...after.snapshot, nonce: previous.nonce },
  }, previous, "stale-nonce");
  const replacement = Number(previous.ptr) === 0x1234 ? "0x5678" : "0x1234";
  const replaced = await requireRefusal(parent, {
    ...after, snapshot: { ...after.snapshot, windows: after.snapshot.windows?.map(win =>
      win.index === after.snapshot.frontWindowIndex ? { ...win, ptr: replacement } : win) },
  }, previous, "replaced-parent");
  await guardedInput(parent, after, previous, open);
  return { target, parent, controls: [owner, stale, replaced] };
}
