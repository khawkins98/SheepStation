/**
 * Copy text that is still being fetched. Resolves true only once the clipboard accepted it, so a
 * caller cannot announce "copied" after a refused write.
 *
 * WHY ClipboardItem with a promise: WebKit allows a clipboard write only during the click. Awaiting
 * the text first and then calling writeText() loses that permission; handing WebKit the promise
 * inside the click keeps it. So call this from the click handler, without waiting for IPC or a timer first.
 */
export async function copyTextFrom(text: Promise<string>): Promise<boolean> {
  try {
    const blob = text.then((value) => new Blob([value], { type: "text/plain" }));
    // The clipboard can refuse without ever reading the promise; keep its rejection handled.
    blob.catch(() => {});
    await navigator.clipboard.write([new ClipboardItem({ "text/plain": blob })]);
    return true;
  } catch {
    return false;
  }
}
