import { errorMessage } from "./command-error.ts";

export type ResizePhase = "idle" | "planning" | "ready" | "queued" | "switching" |
  "deferred" | "completing" | "complete" | "unchanged" | "refused" | "cancelled" | "unknown";

export interface DisplayResizeChoice { width: number; height: number; bits: number }
export interface DisplayResizeState {
  sequence: number; phase: ResizePhase;
  viewportWidth: number; viewportHeight: number;
  currentWidth: number; currentHeight: number;
  targetWidth: number; targetHeight: number; depth: number; error: number;
  currentBits?: number; targetBits?: number; allChoices?: boolean; choices?: DisplayResizeChoice[];
}

export function parseDisplayResizeState(json: string): DisplayResizeState {
  let value: unknown;
  try { value = JSON.parse(json); }
  catch { throw new Error("The emulator returned an invalid screen-change status."); }
  if (!value || typeof value !== "object") throw new Error("The emulator returned an invalid screen-change status.");
  const s = value as Record<string, unknown>;
  const phases = ["idle", "planning", "ready", "queued", "switching", "deferred", "completing",
    "complete", "unchanged", "refused", "cancelled"];
  const dimensions = ["viewportWidth", "viewportHeight", "currentWidth", "currentHeight", "targetWidth", "targetHeight"];
  if (!phases.includes(String(s.phase)) || !Number.isInteger(s.sequence) || Number(s.sequence) < 0
      || Number(s.sequence) > 0xffffffff || !Number.isInteger(s.depth) || !Number.isInteger(s.error)
      || dimensions.some((key) => !Number.isInteger(s[key]) || Number(s[key]) < 0 || Number(s[key]) > 8192)
      || (s.phase === "ready" && (!s.sequence || Number(s.targetWidth) < 320 || Number(s.targetHeight) < 240
        || Number(s.currentWidth) < 1 || Number(s.currentHeight) < 1))) {
    throw new Error("The emulator returned an invalid screen-change status.");
  }
  const validChoice = (c: unknown) => {
    if (!c || typeof c !== "object") return false;
    const v = c as Record<string, unknown>;
    return Number.isInteger(v.width) && Number(v.width) >= 320 && Number(v.width) <= 8192
      && Number.isInteger(v.height) && Number(v.height) >= 240 && Number(v.height) <= 8192
      && [1, 2, 4, 8, 16, 32].includes(Number(v.bits)) && typeof v.bits === "number";
  };
  if ((s.currentBits !== undefined && (typeof s.currentBits !== "number" || ![0, 1, 2, 4, 8, 16, 32].includes(Number(s.currentBits))))
      || (s.targetBits !== undefined && (typeof s.targetBits !== "number" || ![0, 1, 2, 4, 8, 16, 32].includes(Number(s.targetBits))))
      || (s.allChoices !== undefined && typeof s.allChoices !== "boolean")
      || (s.choices !== undefined && (!Array.isArray(s.choices) || s.choices.length > 32
        || s.choices.some((c) => !validChoice(c))
        || new Set(s.choices.map((c) => `${c.width}x${c.height}`)).size !== s.choices.length))) {
    throw new Error("The emulator returned an invalid screen-change status.");
  }
  if (s.phase === "ready" && (s.allChoices === true || s.choices !== undefined)) {
    const choices = s.choices as DisplayResizeChoice[] | undefined;
    if (!choices?.length || !choices.some((c) => c.width === s.targetWidth && c.height === s.targetHeight)) {
      throw new Error("The emulator returned an invalid screen-change status.");
    }
  }
  return s as unknown as DisplayResizeState;
}

export const resizeInProgress = (phase: ResizePhase) =>
  ["queued", "switching", "deferred", "completing", "unknown"].includes(phase);

/** Lock disables automatic window-following, not a deliberate manual choice. */
export const mayRequestDisplayResize = (running: boolean, locked: boolean, browse: boolean) =>
  running && (browse || !locked);

interface ResizeDependencies {
  rpc(action: number, ticket: number, width?: number, height?: number): Promise<DisplayResizeState>;
  askApproval(plan: DisplayResizeState, signal: AbortSignal): Promise<boolean | DisplayResizeChoice | "browse">;
  unchanged?(state: DisplayResizeState): void;
  update(state: DisplayResizeState | null): void;
  fail(message: string): void;
  current(): boolean;
  sleep(ms: number): Promise<void>;
}

/** One confirmation belongs to one live VM/transport and one exact driver proposal.
 * A newer drag cancels an open proposal; it cannot reuse an earlier Yes. Completion
 * comes from genuine DM End, never from the framebuffer's early geometry event. */
export class ConsoleResizeCoordinator {
  private desired: { width: number; height: number; generation: number; browse: boolean } | null = null;
  private latest: { width: number; height: number } | null = null;
  private generation = 0;
  private processing = false;
  private disposed = false;
  private dialog: AbortController | null = null;
  private ticket = 0;
  private last: DisplayResizeState | null = null;

  constructor(private readonly deps: ResizeDependencies) {}

  request(width: number, height: number, browse = false) {
    if (!this.valid()) return;
    // Native echoes can arrive during approval or Browse cancellation. Only
    // compare with the newest intent so A -> B -> A still supersedes B.
    if (!browse && this.latest?.width === width && this.latest.height === height) return;
    this.latest = { width, height };
    this.desired = { width, height, browse, generation: ++this.generation };
    this.dialog?.abort();
    if (!this.processing) void this.drain();
  }

  dispose() {
    this.disposed = true;
    this.desired = null;
    this.dialog?.abort();
    // Cancellation only removes host intent before Begin; an active guest
    // transaction must finish even after its Console closes.
    if (this.ticket) void this.deps.rpc(3, this.ticket).catch(() => {});
    this.deps.update(null);
  }

  private valid() { return !this.disposed && this.deps.current(); }
  private publish(state: DisplayResizeState | null) {
    this.last = state;
    if (this.valid()) this.deps.update(state);
  }
  private async status(): Promise<DisplayResizeState> {
    const state = await this.deps.rpc(0, this.ticket);
    if (state.sequence !== this.ticket) throw new Error("The Mac's screen-change request was replaced.");
    return state;
  }
  private async drain() {
    this.processing = true;
    try {
      while (this.desired && this.valid()) {
        const request = this.desired;
        this.desired = null;
        let state = await this.deps.rpc(request.browse ? 4 : 1, 0, request.width, request.height);
        this.ticket = state.sequence;
        if (!this.valid()) { await this.deps.rpc(3, this.ticket); break; }
        // Another Console/older client may already own a transaction. Wait
        // for it, then obtain a fresh proposal instead of adopting its consent.
        if (resizeInProgress(state.phase)) {
          while (this.valid() && resizeInProgress(state.phase)) {
            this.publish(state); await this.deps.sleep(200); state = await this.status();
          }
          this.desired ??= request;
          continue;
        }
        let polls = 0;
        while (state.phase === "planning" && this.valid() && request.generation === this.generation) {
          this.publish(state);
          if (++polls > 150) throw new Error("The Mac is not ready to offer screen resolutions. Try again after its desktop appears.");
          await this.deps.sleep(200); state = await this.status();
        }
        if (!this.valid() || request.generation !== this.generation) {
          await this.deps.rpc(3, this.ticket); continue;
        }
        if (state.phase === "unchanged") { this.publish(null); this.deps.unchanged?.(state); continue; }
        if (state.phase !== "ready") throw new Error(state.error === -3
          ? "The window changed size, but the Mac driver did not offer a compatible screen resolution. The current desktop is still scaled to fit."
          : "The Mac could not confirm its available screen resolutions. Its current resolution was kept; try again after the desktop is ready.");
        this.publish(null);
        const dialog = new AbortController(); this.dialog = dialog;
        const yes = await this.deps.askApproval(state, dialog.signal);
        this.dialog = null;
        if (yes === "browse" && this.valid() && request.generation === this.generation) {
          await this.deps.rpc(3, this.ticket);
          // Cancellation can yield to a newer physical drag. Its viewport owns
          // the next proposal; an older Browse must not overwrite that intent.
          if (this.valid() && request.generation === this.generation) {
            this.desired = { ...request, browse: true };
          }
          continue;
        }
        if (!yes || !this.valid() || request.generation !== this.generation) {
          await this.deps.rpc(3, this.ticket); continue;
        }
        // Show feedback immediately after Yes. ACK means queued, not finished.
        this.publish({ ...state, phase: "queued", ...(typeof yes === "object"
          ? { targetWidth: yes.width, targetHeight: yes.height, targetBits: yes.bits } : {}) });
        state = typeof yes === "object"
          ? await this.deps.rpc(2, this.ticket, yes.width, yes.height)
          : await this.deps.rpc(2, this.ticket);
        while (this.valid() && resizeInProgress(state.phase)) {
          this.publish(state); await this.deps.sleep(200); state = await this.status();
        }
        if (!this.valid()) break;
        if (state.phase !== "complete" && state.phase !== "unchanged") {
          this.publish(null); // A genuine refusal is known, unlike a lost reply.
          throw new Error(state.error === -4
            ? "The Mac's available resolution changed. Resize the window again to review a new choice."
            : "Mac OS could not complete the screen resolution change.");
        }
        this.publish(null);
      }
    } catch (error) {
      if (this.valid()) {
        // Lost confirmation/status replies cannot prove that a guest switch
        // stopped. Keep an explicit unknown state instead of claiming success.
        if (this.last && resizeInProgress(this.last.phase)) {
          this.publish({ ...this.last, phase: "unknown" });
          this.deps.fail(errorMessage(error));
          // The native call may have succeeded before its reply was lost.
          // Reconnect/read the same ticket; never repeat the confirmation.
          while (this.valid()) {
            await this.deps.sleep(1000);
            if (!this.valid()) break;
            try {
              const recovered = await this.deps.rpc(0, this.ticket);
              if (recovered.sequence !== this.ticket) {
                this.publish(null);
                this.deps.fail("The Mac's screen-change request was replaced; completion could not be verified.");
                break;
              }
              if (resizeInProgress(recovered.phase)) { this.publish(recovered); continue; }
              this.publish(null);
              if (recovered.phase !== "complete" && recovered.phase !== "unchanged") this.deps.fail("Mac OS did not complete the screen resolution change.");
              break;
            } catch { /* Keep the unknown status until the live transport recovers or closes. */ }
          }
        } else {
          if (this.ticket) void this.deps.rpc(3, this.ticket).catch(() => {});
          this.publish(null);
          this.deps.fail(errorMessage(error));
        }
      }
    } finally {
      if (!this.desired) this.latest = null;
      this.processing = false;
      if (this.desired && this.valid()) void this.drain();
    }
  }
}

/** Approval belongs to one supervised run, including across same-PID Restart.
 * Read-only supervisor snapshots can arrive out of order. Neither a delayed
 * request nor an old restart event may dispose a newer run's confirmation. */
export class ConsoleResizeSessions {
  private owners = new Map<string, { runId: number; controller: ConsoleResizeCoordinator }>();
  private runs = new Map<string, number>();
  private requests = new Map<string, symbol>();

  get(id: string): ConsoleResizeCoordinator | undefined { return this.owners.get(id)?.controller; }

  beginRequest(id: string): symbol {
    const token = Symbol(id);
    this.requests.set(id, token);
    return token;
  }

  forRun(id: string, token: symbol, runId: number, create: () => ConsoleResizeCoordinator): ConsoleResizeCoordinator | null {
    if (this.requests.get(id) !== token || !this.validRun(runId) || runId < (this.runs.get(id) ?? 0)) return null;
    this.runs.set(id, runId);
    let owner = this.owners.get(id);
    if (owner && owner.runId !== runId) {
      this.owners.delete(id);
      owner.controller.dispose();
      owner = undefined;
    }
    if (!owner) {
      owner = { runId, controller: create() };
      this.owners.set(id, owner);
    }
    return owner.controller;
  }

  isCurrent(id: string, runId: number): boolean { return this.owners.get(id)?.runId === runId; }

  restarted(payload: { id?: string; runId?: number } | undefined, currentRunId: number | undefined): void {
    const id = payload?.id;
    const runId = payload?.runId;
    // The event's owner must still be the supervisor's current run. A queued
    // event from an exited/replaced reader is not authority over a new dialog.
    if (!id || !this.validRun(runId) || currentRunId !== runId || runId < (this.runs.get(id) ?? 0)) return;
    this.runs.set(id, runId);
    const owner = this.owners.get(id);
    if (owner && owner.runId < runId) {
      this.owners.delete(id);
      owner.controller.dispose();
    }
  }

  clear(id: string): void {
    const owner = this.owners.get(id);
    this.owners.delete(id);
    this.runs.delete(id);
    this.requests.delete(id);
    owner?.controller.dispose();
  }

  private validRun(runId: unknown): runId is number {
    return typeof runId === "number" && Number.isSafeInteger(runId) && runId > 0;
  }
}
