export type StageProgress = {
  version: number;
  phase: string;
  completed: number | null;
  total: number | null;
  item?: string | null;
  itemIndex?: number | null;
  itemTotal?: number | null;
};

export function measuredPercent(progress: StageProgress): number | null {
  const { completed, total } = progress;
  if (progress.version !== 1 || completed === null || total === null ||
      !Number.isFinite(completed) || !Number.isFinite(total) ||
      completed < 0 || total <= 0 || completed > total) return null;
  return Math.floor((completed / total) * 100);
}

function itemPrefix(progress: StageProgress): string {
  const title = typeof progress.item === "string" ? progress.item.trim() : "";
  const hasCounts = typeof progress.itemIndex === "number"
    && typeof progress.itemTotal === "number"
    && Number.isFinite(progress.itemIndex)
    && Number.isFinite(progress.itemTotal)
    && progress.itemIndex >= 1
    && progress.itemTotal >= 1
    && progress.itemIndex <= progress.itemTotal;
  if (title && hasCounts) return `${title} (${progress.itemIndex} of ${progress.itemTotal}): `;
  if (title) return `${title}: `;
  if (hasCounts) return `Item ${progress.itemIndex} of ${progress.itemTotal}: `;
  return "";
}

export function progressDetail(progress: StageProgress): string {
  const prefix = itemPrefix(progress);
  const percent = measuredPercent(progress);
  if (progress.phase === "fetch") {
    const body = percent === null ? "Downloading; the source did not provide a total size."
      : `Downloaded ${percent}% (${progress.completed!.toLocaleString()} of ${progress.total!.toLocaleString()} bytes).`;
    return `${prefix}${body}`;
  }
  if (progress.phase === "verify") return `${prefix}Checking the completed download.`;
  if (progress.phase === "prepare") {
    return prefix ? `${prefix}Unpacking package…` : "Unpacking and building a disc Mac OS can read.";
  }
  if (progress.phase === "finalize") return `${prefix}Finishing the Mac-readable disc image.`;
  if (progress.phase === "cache-hit") return `${prefix}Using the completed cached copy.`;
  return `${prefix}Working…`;
}
