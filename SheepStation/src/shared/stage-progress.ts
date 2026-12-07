export type StageProgress = {
  version: number;
  phase: string;
  completed: number | null;
  total: number | null;
};

export function measuredPercent(progress: StageProgress): number | null {
  const { completed, total } = progress;
  if (progress.version !== 1 || completed === null || total === null ||
      !Number.isFinite(completed) || !Number.isFinite(total) ||
      completed < 0 || total <= 0 || completed > total) return null;
  return Math.floor((completed / total) * 100);
}

export function progressDetail(progress: StageProgress): string {
  const percent = measuredPercent(progress);
  if (progress.phase === "fetch") {
    return percent === null ? "Downloading; the source did not provide a total size."
      : `Downloaded ${percent}% (${progress.completed!.toLocaleString()} of ${progress.total!.toLocaleString()} bytes).`;
  }
  if (progress.phase === "verify") return "Checking the completed download.";
  if (progress.phase === "prepare") return "Unpacking and building a disc Mac OS can read.";
  if (progress.phase === "finalize") return "Finishing the Mac-readable disc image.";
  if (progress.phase === "cache-hit") return "Using the completed cached copy.";
  return "Working…";
}
