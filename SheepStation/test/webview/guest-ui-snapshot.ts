import { spawnSync } from "node:child_process";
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
  modalActive?: boolean;
  frontWindowIsDialogRecord?: boolean;
  menuBar?: { menus?: Array<{ title?: string }> };
  uiOwnership?: { process?: {
    name?: string; nameHex?: string; typeHex?: string; signatureHex?: string;
    appSpec?: { name?: string; nameHex?: string };
  } };
  nonce?: string;
  ticks?: number;
  frontWindowIndex?: number;
  windows?: Array<{
    index: number; title?: string; active?: boolean; visible?: boolean; suspect?: boolean;
    collapsed?: boolean; ptr?: string; isDialog?: boolean;
  }>;
}

// Reuse the fail-closed Python consumer rather than implementing a weaker
// second Process Manager validator in this WebDriver client. Run it only before
// the workload: synchronous guest observations must not charge the pacing clock.
export function qualifiedOwner(snapshot: FinderContext, name: string, type: string, signature = ""): boolean {
  const e2e = path.resolve("../SheepShaver/e2e");
  const result = spawnSync(path.join(e2e, ".venv/bin/python"), ["-c", [
    "import json,sys",
    "from sse2e.uidump import validate_foreground",
    "d=json.load(sys.stdin)",
    "p=validate_foreground(d,d['nonce'])",
    "print(json.dumps(p.named(sys.argv[1]) and p.type_hex==sys.argv[2] and (not sys.argv[3] or p.signature_hex==sys.argv[3])))",
  ].join("\n"), name, type, signature], { cwd: e2e, input: JSON.stringify(snapshot), encoding: "utf8", timeout: 5_000 });
  if (result.status !== 0) throw new Error(`Foreground UI qualification refused: ${result.stderr || result.error}`);
  return JSON.parse(result.stdout) === true && snapshot.modalActive === false
    && snapshot.frontWindowIsDialogRecord === false;
}

export function qualifiedFinderOwnsGuest(snapshot: FinderContext): boolean {
  return qualifiedOwner(snapshot, "Finder", "464e4452", "4d414353")
    && ["File", "Special"].every((title) => snapshot.menuBar?.menus?.some((menu) => menu.title === title));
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

function observe(snapshot: FinderContext) {
  return { snapshot, qualified: qualifiedFinderOwnsGuest(snapshot) };
}

type Observation = ReturnType<typeof observe>;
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
async function requireRefusal(parent: string, sample: Observation, previous: Context, reason: string) {
  let inputs = 0;
  try {
    await guardedInput(parent, sample, previous, async () => { inputs++; });
  } catch (error) {
    if (!(error instanceof FinderRefusal) || error.reason !== reason || inputs !== 0) throw error;
    return { before: "open", reason: error.reason, inputs };
  }
  throw new Error(`Finder guard admitted ${reason} (${inputs} input calls)`);
}

export type FinderTarget = "Exchange" | "optical" | "UnClassic" | "Software Center" | "Firefox";

export async function guardedFinderOpen(
  target: FinderTarget, read: () => Promise<FinderContext>,
  select: () => Promise<unknown>, open: () => Promise<unknown>,
) {
  const parent = target === "Firefox" || target === "Software Center" ? "UnClassic" : "Desktop";
  const previous = await guardedInput(parent, observe(await read()), undefined, select);
  const after = observe(await read());
  // Only mutate copies. Validate the real response first so a natural refusal
  // is never counted as a successful negative control.
  finderContext(after.snapshot, after.qualified, parent, previous);
  // Leave the parent, menus, nonce and PSN consistency intact. The genuine
  // Process Manager validator must parse a different, well-formed owner.
  // A malformed receipt throws instead of counting as a successful refusal.
  const ownership = after.snapshot.uiOwnership;
  const process = ownership?.process;
  const name = { name: "SimpleText", nameHex: "53696d706c6554657874" };
  const owner = await requireRefusal(parent, observe({
    ...after.snapshot,
    uiOwnership: { ...ownership, process: {
      ...process, ...name, typeHex: "4150504c", signatureHex: "74747874",
      appSpec: { ...process?.appSpec, ...name },
    } },
  }), previous, "unqualified-owner");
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
