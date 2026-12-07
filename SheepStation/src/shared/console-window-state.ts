export interface ConsoleWindowFrame {
  x: number;
  y: number;
  width: number;
  height: number;
}

export interface ConsoleMonitorFrame {
  workArea: ConsoleWindowFrame;
}

export interface ConsoleRestorePlan extends ConsoleWindowFrame {
  usedFallbackMonitor: boolean;
}

export interface StoredConsoleWindowState extends ConsoleWindowFrame {
  version: 2;
  fullscreen: boolean;
}

/** Refuse legacy physical coordinates because their source display scale was not stored. */
export function parseStoredConsoleWindowState(raw: string | null): StoredConsoleWindowState | null {
  try {
    const value = JSON.parse(raw || "null") as Partial<StoredConsoleWindowState> | null;
    if (!value || value.version !== 2 || typeof value.fullscreen !== "boolean") return null;
    const numbers = [value.x, value.y, value.width, value.height];
    if (!numbers.every((number) => typeof number === "number" && Number.isFinite(number))) return null;
    if (value.width! <= 0 || value.height! <= 0 || value.width! > 100_000 || value.height! > 100_000 ||
        Math.abs(value.x!) > 1_000_000 || Math.abs(value.y!) > 1_000_000) return null;
    return value as StoredConsoleWindowState;
  } catch {
    return null;
  }
}

/** Convert one Tauri macOS physical frame with its own scale onto the shared logical desktop. */
export function logicalConsoleFrame(frame: ConsoleWindowFrame, scaleFactor: number): ConsoleWindowFrame {
  if (!Number.isFinite(scaleFactor) || scaleFactor <= 0) {
    throw new RangeError("window/monitor scale factor must be positive");
  }
  return {
    x: frame.x / scaleFactor,
    y: frame.y / scaleFactor,
    width: frame.width / scaleFactor,
    height: frame.height / scaleFactor,
  };
}

function intersectionArea(left: ConsoleWindowFrame, right: ConsoleWindowFrame): number {
  const width = Math.max(0, Math.min(left.x + left.width, right.x + right.width) - Math.max(left.x, right.x));
  const height = Math.max(0, Math.min(left.y + left.height, right.y + right.height) - Math.max(left.y, right.y));
  return width * height;
}

function clampFrame(
  saved: ConsoleWindowFrame,
  monitor: ConsoleMonitorFrame,
  minimumLogicalSize: { width: number; height: number },
  center: boolean,
): ConsoleWindowFrame {
  const area = monitor.workArea;
  const width = Math.min(
    Math.max(saved.width, minimumLogicalSize.width),
    area.width,
  );
  const height = Math.min(
    Math.max(saved.height, minimumLogicalSize.height),
    area.height,
  );
  const x = center
    ? area.x + (area.width - width) / 2
    : Math.min(Math.max(saved.x, area.x), area.x + area.width - width);
  const y = center
    ? area.y + (area.height - height) / 2
    : Math.min(Math.max(saved.y, area.y), area.y + area.height - height);
  return { x, y, width, height };
}

/**
 * Plan a fully visible normal Console frame in macOS logical desktop points.
 *
 * A real intersection preserves the user's chosen display and clamps only what
 * a resolution/work-area change made invalid. If that display disappeared,
 * there is no meaningful old position to preserve: center the normalized frame
 * on the primary monitor. Keeping the entire policy logical is essential:
 * Tauri's macOS physical global coordinates are scaled independently for each
 * monitor, so comparing them directly breaks mixed Retina/non-Retina layouts.
 * Returning null is reserved for the topology race in
 * which macOS reports no usable display; Tauri's safe placement then wins.
 */
export function planConsoleWindowRestore(
  saved: ConsoleWindowFrame,
  monitors: readonly ConsoleMonitorFrame[],
  primaryMonitor: ConsoleMonitorFrame | null,
  minimumLogicalSize: { width: number; height: number },
): ConsoleRestorePlan | null {
  const intersecting = monitors
    .map((monitor, index) => ({ monitor, index, overlap: intersectionArea(saved, monitor.workArea) }))
    // Keep the platform order as the deterministic tie-break. This matters for
    // mirrored displays, whose work areas can be identical.
    .sort((left, right) => right.overlap - left.overlap || left.index - right.index)[0];

  if (intersecting && intersecting.overlap > 0) {
    return {
      ...clampFrame(saved, intersecting.monitor, minimumLogicalSize, false),
      usedFallbackMonitor: false,
    };
  }

  const fallback = primaryMonitor ?? monitors[0] ?? null;
  if (!fallback) return null;
  return {
    ...clampFrame(saved, fallback, minimumLogicalSize, true),
    usedFallbackMonitor: true,
  };
}
