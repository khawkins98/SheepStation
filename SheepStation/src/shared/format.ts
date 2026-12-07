/**
 * Presentation helpers: no DOM, no IPC, no module state.
 *
 * Moved out of main.ts unchanged (#814).
 */

export function fileName(path: string): string {
  return path.split("/").pop() || path;
}

/**
 * A megabyte count as prose: `8000` -> `8,000`.
 *
 * For text the user READS only. The size input stays plain digits, because its validator
 * is a strict /^\d+$/ -- deliberately, so "250abc" and "2.5" cannot be silently
 * reinterpreted -- and a field that displays a format it then rejects is its own bug.
 */
export function formatMb(mb: number): string {
  return mb.toLocaleString("en-US");
}

export function displayResolution(screen: string): string {
  const match = screen.match(/(?:win|full)\/(\d+)\/(\d+)/);
  return match ? `${match[1]}×${match[2]}` : screen;
}

export function formatLastBooted(ts: string | null | undefined): string {
  if (!ts) return "";
  const secs = parseInt(ts);
  if (isNaN(secs)) return "";
  const d = new Date(secs * 1000);
  return d.toLocaleDateString(undefined, { month: "short", day: "numeric", year: "numeric" });
}

export function formatElapsed(launchTs: number): string {
  const secs = Math.floor((Date.now() - launchTs) / 1000);
  if (secs < 60) return `${secs}s`;
  const mins = Math.floor(secs / 60);
  const remSecs = secs % 60;
  if (mins < 60) return `${mins}m ${remSecs}s`;
  return `${Math.floor(mins / 60)}h ${mins % 60}m`;
}

export const formatGiB = (bytes: number) => `${(bytes / (1024 ** 3)).toFixed(2)} GiB`;
