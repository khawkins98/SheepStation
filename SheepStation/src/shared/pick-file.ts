/**
 * The native file picker, behind the indirection the WebDriver harness mocks.
 *
 * Shared because the Inspector window opens saved profile sessions and the Library opens ROMs,
 * disks and media. Moved out of main.ts unchanged (#814).
 */
import { openDialog } from "../native-dialog";

export async function pickFile(
  title: string,
  filters?: { name: string; extensions: string[] }[]
): Promise<string | null> {
  const result = await openDialog({ title, filters, multiple: false, directory: false });
  if (typeof result === "string") return result;
  if (result && "path" in result) return (result as { path: string }).path;
  return null;
}

/**
 * The same picker, allowing several files at once.
 *
 * Copying onto a writable volume takes ONE coherence window per user action, not one
 * per file -- so the picker has to be able to return the whole batch, or the batching
 * that makes the mechanism bearable would be undone at the first step.
 */
export async function pickFiles(
  title: string,
  filters?: { name: string; extensions: string[] }[]
): Promise<string[]> {
  const result = await openDialog({ title, filters, multiple: true, directory: false });
  if (!result) return [];
  const items = Array.isArray(result) ? result : [result];
  return items
    .map((item) => (typeof item === "string" ? item : (item as { path?: string }).path))
    .filter((path): path is string => typeof path === "string" && path.length > 0);
}

/**
 * Choose a FOLDER of Mac files.
 *
 * A separate call, not a flag, because Tauri's dialog exposes `directory` as one-or-the-other:
 * a single native panel cannot offer both here. That is why this existed as a gap at all --
 * dropping a folder onto the window staged it correctly while the picker silently could not
 * select one, so the same capability had two doors with different rules (#1007 item 5).
 *
 * Two explicit doors is the honest shape: one per kind, both able to do what they say.
 */
export async function pickFolder(title: string): Promise<string | null> {
  const result = await openDialog({ title, multiple: false, directory: true });
  if (typeof result === "string") return result;
  if (result && "path" in result) return (result as { path: string }).path;
  return null;
}
