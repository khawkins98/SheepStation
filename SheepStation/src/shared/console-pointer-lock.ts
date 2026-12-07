import { releaseChord } from "./release-chord.ts";

/**
 * Pointer capture guidance copy for the native SDL3 display window.
 */
export function lockButtonTitle(
  locked: boolean,
  hotkeyPref: string | undefined | null,
): string {
  const chord = releaseChord(hotkeyPref);
  if (locked) {
    return `Input captured — press ${chord} to release`;
  }
  return `Click inside display to capture pointer · Press ${chord} to release`;
}
