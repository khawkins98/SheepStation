import type { GuestVmRuntimeStatus } from "./ipc-types.ts";

/**
 * Keeps asynchronous status replies bound to the supervised launch that requested them.
 * Tauri replies can arrive after a stop/restart; VM id alone is not a sufficient identity.
 */
export class GuestVmStatusCache {
  private readonly values = new Map<string, GuestVmRuntimeStatus>();
  private readonly epochs = new Map<string, number>();
  private readonly expectedRuns = new Map<string, number>();
  private readonly restartFences = new Map<string, number>();

  value(id: string): GuestVmRuntimeStatus | undefined { return this.values.get(id); }

  clear(id: string): void {
    this.values.delete(id);
    this.expectedRuns.delete(id);
    this.restartFences.delete(id);
    this.epochs.set(id, (this.epochs.get(id) ?? 0) + 1);
  }

  /**
   * A requested guest restart does not terminate the old wrapper immediately. Keep its known
   * generation as a fence, so polling cannot re-adopt its receipt while the replacement run has
   * not been published by the supervisor yet.
   */
  restartPending(id: string, runId: number): void {
    this.values.delete(id);
    this.expectedRuns.set(id, runId);
    this.restartFences.set(id, runId);
    this.epochs.set(id, (this.epochs.get(id) ?? 0) + 1);
  }

  expectRun(id: string, runId: number): void {
    const fenced = this.restartFences.get(id);
    if (fenced === runId) return;
    if (fenced !== undefined) this.restartFences.delete(id);
    if (this.expectedRuns.get(id) !== runId) {
      this.values.delete(id);
      this.expectedRuns.set(id, runId);
      this.epochs.set(id, (this.epochs.get(id) ?? 0) + 1);
    }
  }

  requestEpoch(id: string): number { return this.epochs.get(id) ?? 0; }

  apply(id: string, epoch: number, status: GuestVmRuntimeStatus | null): boolean {
    if (epoch !== this.requestEpoch(id)) return false;
    if (this.restartFences.has(id)) return false;
    if (!status) { this.values.delete(id); return true; }
    if (this.expectedRuns.get(id) !== undefined && this.expectedRuns.get(id) !== status.runId) return false;
    const previous = this.values.get(id);
    if (previous?.runId === status.runId && previous.observed && !status.observed) return false;
    this.values.set(id, status);
    return true;
  }
}
