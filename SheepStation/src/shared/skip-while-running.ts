/**
 * Wrap a timer callback so a tick that arrives while the previous one is still awaiting is
 * skipped instead of run alongside it.
 *
 * `setInterval` does not wait for an async callback. The Library's status poll awaits several IPC
 * calls per running Mac, so with a slow backend two polls overlapped and both reported the same
 * stop. Skipping loses nothing: the next tick reads the same state. Only for timer ticks; a
 * caller that awaits the poll for a fresh result must keep calling the poll directly.
 *
 * A rejected tick is reported and the gate reopens, because a poll that stayed "busy" after one
 * failure would silently stop all status updates.
 */
export function skipWhileRunning(
  task: () => Promise<void>,
  onError: (err: unknown) => void = (err) => console.error("periodic task failed:", err),
): () => Promise<void> {
  let running = false;
  return async () => {
    if (running) return;
    running = true;
    try {
      await task();
    } catch (err) {
      onError(err);
    } finally {
      running = false;
    }
  };
}
