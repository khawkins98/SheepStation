export interface VdeLaunchReport {
  launchId: number;
  detail: string | null;
}

/** One Console's view of its Mac's most recent process launch, including after exit. */
export class VdeLaunchNotice {
  private latest: VdeLaunchReport | null = null;
  private dismissedLaunchId: number | null = null;

  get visible(): VdeLaunchReport | null {
    return this.latest?.detail && this.latest.launchId !== this.dismissedLaunchId ? this.latest : null;
  }

  observe(report: VdeLaunchReport): boolean {
    if (this.latest && report.launchId <= this.latest.launchId) {
      // The report can gain an error once. A pending snapshot from before the
      // stderr reader saw it, or one from an earlier process, cannot clear it.
      if (report.launchId < this.latest.launchId || this.latest.detail || !report.detail) return false;
    }
    const previous = this.visible;
    this.latest = report;
    return previous !== this.visible;
  }

  dismiss(launchId: number): boolean {
    if (this.visible?.launchId !== launchId) return false;
    this.dismissedLaunchId = launchId;
    return true;
  }
}
