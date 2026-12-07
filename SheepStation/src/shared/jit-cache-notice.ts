/**
 * Plain-language notice for the emulator's repeated code-cache flush advisory (#2601).
 *
 * The emulator prints `[JIT-CACHE] warning:` once when its translated-code cache is flushed three
 * or more times in ten minutes. An occasional flush is normal and cheap; repeated ones mean the
 * running programs' working set does not fit the cache, so the Mac keeps re-translating code and
 * runs slower. This text says that, and says where the setting is. It does NOT promise that a
 * bigger cache fixes the slowdown: the emulator reports the rate, not the cure.
 */
export const JIT_CACHE_NOTICE =
  "This Mac keeps refilling its translated-code cache, which can make it feel slower. "
  + "Try a larger cache: turn on Expert mode in SheepStation → Settings…, shut this Mac down, open "
  + "Mac Settings → Advanced, and raise JIT Cache Size (for example to 512 MB). It mostly "
  + "reserves address space rather than using memory up front. Help → SheepStation Help has details.";

/** True when the app should show the notice for a payload from the `jit-cache-warning` event. */
export function shouldShowJitCacheNotice(shown: Set<string>, vmId: string | undefined): boolean {
  // Once per VM per app session: the emulator already re-arms its own warning, and a toast
  // that repeats every few minutes would be noise on a Mac the user has already been told about.
  const key = vmId ?? "";
  if (shown.has(key)) return false;
  shown.add(key);
  return true;
}
