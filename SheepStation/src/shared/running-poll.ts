/**
 * The running-status poll every SheepStation window runs, plus the start reports a Console hears
 * from the Library (#3689).
 *
 * WHY (technical): a window learns which Macs run from `get_running_vms`, polled every 2 s. Its
 * reaction to a change -- a Mac that started drops its last refusal and re-renders; a Mac that
 * stopped asks the supervisor why (`noteAdmissionTimeout`) and re-renders -- fires only when two
 * polls differ. The Library starts a Mac itself, so it always sees the change. A Console did not:
 * a launcher that exited between two of its polls (admission-wait scenario 7, ENOTDIR on the
 * shared admission root) was never seen running, so the Console never asked why and kept a plain
 * stopped heading. Plain terms: a Mac that failed to start could look merely switched off.
 *
 * HOW: a start report (the Library's `vm-running-state { running: true }`, or a Console created by
 * that Start) is kept in its OWN set, never merged into the authoritative running set. A poll
 * treats a report as "was running" only when computing stops, so:
 *   - a healthy start is still a real transition (previous poll: stopped; this poll: running), so
 *     it re-renders and drops the last refusal exactly as before;
 *   - a start that already ended is seen as a stop, which asks the supervisor why.
 * Each report carries a generation. A poll admits only reports made BEFORE it queried the backend;
 * a report that lands while a poll is in flight waits for the next poll, so a poll that asked
 * before the launch cannot turn a live Mac into a false stop. A failed backend query changes
 * nothing and keeps the reports.
 *
 * What this does NOT establish: that the Mac really started (the next poll decides), or anything
 * for a Console reopened later without a report (by design it then says nothing new).
 */

export interface RunningPollEffects {
  /** A Mac this window had not seen running now runs. */
  started(id: string): void;
  /** A Mac this window saw (or was told) was running has stopped. */
  stopped(id: string): Promise<void>;
  /** The authoritative set changed; adopt `next` and refresh the view. */
  changed(next: Set<string>): Promise<void>;
}

export interface RunningPollDeps {
  /** The backend's running set, or null when the query failed (transient IPC failure). */
  query(): Promise<Set<string> | null>;
  /** This window's authoritative running set from the previous poll (plus its own Starts). */
  current(): ReadonlySet<string>;
  effects: RunningPollEffects;
}

export class RunningPoller {
  private readonly reports = new Map<string, number>();
  private generation = 0;

  constructor(private readonly deps: RunningPollDeps) {}

  /**
   * Record another window's start report. Only `{ id: onlyVmId, running: true }` counts: stop
   * reports are ignored, because the poll must stay the only path that records a stop (it is the
   * path that asks why). Returns true when the report was recorded.
   */
  noteStartReport(payload: unknown, onlyVmId: string): boolean {
    const report = payload as { id?: unknown; running?: unknown } | null | undefined;
    if (!report || report.running !== true || report.id !== onlyVmId) return false;
    this.generation += 1;
    this.reports.set(onlyVmId, this.generation);
    return true;
  }

  /** Reports not yet consumed by a poll (for tests and diagnostics). */
  pendingReports(): string[] {
    return [...this.reports.keys()];
  }

  /**
   * One poll. Returns the backend set it acted on and whether anything changed, or null when the
   * query failed.
   */
  async poll(): Promise<{ running: Set<string>; changed: boolean } | null> {
    const askedAt = this.generation;
    const next = await this.deps.query();
    if (next === null) return null;
    const previous = this.deps.current();
    const admitted = [...this.reports].filter(([, made]) => made <= askedAt).map(([id]) => id);
    for (const id of admitted) this.reports.delete(id);
    const started = [...next].filter((id) => !previous.has(id));
    const stopped = [...new Set([...previous, ...admitted])].filter((id) => !next.has(id));
    if (started.length === 0 && stopped.length === 0) return { running: next, changed: false };
    for (const id of started) this.deps.effects.started(id);
    for (const id of stopped) await this.deps.effects.stopped(id);
    await this.deps.effects.changed(next);
    return { running: next, changed: true };
  }
}
