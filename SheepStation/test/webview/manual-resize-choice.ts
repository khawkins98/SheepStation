/** Test-only size override; the production chooser still supplies every mode/depth. */
export function manualResizeSize(
  phase: string,
  override: string | undefined,
  nativeAtiGraphics = phase === "ati-resize",
): { width: number; height: number } {
  if (override === undefined) {
    return nativeAtiGraphics ? { width: 800, height: 600 } : { width: 1280, height: 720 };
  }
  if (phase !== "ati-resize") throw new Error("Manual size override requires the native ATI resize test");
  const match = /^([1-9][0-9]{2,3})x([1-9][0-9]{2,3})$/.exec(override);
  if (!match) throw new Error("NS_TEST_RESIZE_MANUAL_SIZE must be WIDTHxHEIGHT");
  const width = Number(match[1]), height = Number(match[2]);
  if (width < 320 || height < 240 || width > 2048 || height > 2048) {
    throw new Error("Manual size override exceeds the native test bounds");
  }
  return { width, height };
}

export function offeredManualResizeChoice(
  choices: ReadonlyArray<{ width: number; height: number; bits: number }>,
  preferred: { width: number; height: number },
): { index: number; selected: { width: number; height: number; bits: number } } {
  const index = choices.findIndex((choice) => choice.width === preferred.width && choice.height === preferred.height);
  if (index < 0) throw new Error("The registered manual-choice control is not offered on this host");
  const selected = choices[index];
  if (![8, 16, 32].includes(selected.bits)) throw new Error("Manual choice has no supported advertised pixel depth");
  return { index, selected: { ...selected } };
}
