/**
 * How to spell the "give the keyboard and mouse back to macOS" chord.
 *
 * One source, because there were three. The native menu hardcoded Cmd-Shift-F5, the Console
 * toolbar's tooltip said "also Ctrl-F5", and the fullscreen overlay derived it from the
 * `hotkey` pref -- a bitmask the emulator actually honours, and whose default is Ctrl. Two of
 * the three were therefore telling users a chord the emulator was not listening for.
 *
 * The pref wins: it is the one the emulator reads.
 */
export function releaseChord(hotkeyPref: string | undefined | null): string {
  const bits = Number.parseInt(hotkeyPref || "1", 10) || 1;
  const mods: string[] = [];
  if (bits & 1) mods.push("Ctrl");
  if (bits & 2) mods.push("Opt");
  if (bits & 4) mods.push("Cmd");
  // A bitmask of 0, or one with only unknown bits set, would otherwise produce a bare "F5"
  // and claim the guest can be released with a single key it does not listen for.
  if (mods.length === 0) mods.push("Ctrl");
  return `${mods.join("+")}+F5`;
}
