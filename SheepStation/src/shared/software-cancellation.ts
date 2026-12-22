import { errorMessage } from "./command-error.ts";

export type CancellationOutcome =
  | { kind: "accepted" }
  | { kind: "rejected"; detail: string };

/**
 * Keep the overlay honest when the backend does not accept a cancellation request.
 * A rejected boolean and a transport/backend error are both actionable failures, not proof that
 * work stopped; the caller must therefore re-enable Cancel instead of leaving a terminal-looking
 * Cancelling state over work that may still be running.
 */
export async function requestSoftwareCancellation(
  cancel: () => Promise<boolean>,
): Promise<CancellationOutcome> {
  try {
    return await cancel()
      ? { kind: "accepted" }
      : { kind: "rejected", detail: "The operation could not be stopped yet. You can try Cancel again." };
  } catch (err) {
    return {
      kind: "rejected",
      detail: `Cancellation was not accepted: ${errorMessage(err)}. You can try Cancel again.`,
    };
  }
}
