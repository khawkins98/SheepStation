/**
 * Whether this window should tell the backend what the native menu ought to show.
 *
 * The dedup key records what THIS window last sent. Each Tauri window runs its own JS
 * context, so it is not a record of what the native menu currently shows -- the menu shows
 * whatever window spoke most recently, which may be a different one.
 *
 * That gap is a real bug, not a theoretical one. Library front, focus a Mac window, focus
 * back to the Library: the Library recomputes a key identical to the one it last sent and
 * returns without speaking, so the menu keeps the Mac window's state -- including the flag
 * that leaves Full Screen enabled with the Library front.
 *
 * Regaining focus therefore has to resend even when nothing about this window changed.
 * See the IA spec, section 3.9.5.
 */
export function shouldResendMenuState(
  key: string,
  lastKey: string,
  focusChanged: boolean,
): boolean {
  return focusChanged || key !== lastKey;
}
