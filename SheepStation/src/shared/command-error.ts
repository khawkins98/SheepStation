import type { CommandError, CommandErrorCode } from "./ipc-types.ts";

/**
 * Type guard for structured `CommandError` objects returned across Tauri IPC (`#98 4D`).
 */
export function isCommandError(err: unknown): err is CommandError {
  return (
    err !== null &&
    typeof err === "object" &&
    !(err instanceof Error) &&
    "code" in err &&
    "message" in err &&
    typeof (err as { code: unknown }).code === "string" &&
    typeof (err as { message: unknown }).message === "string"
  );
}

/**
 * Extracts the typed `CommandErrorCode` when `err` is a structured IPC `CommandError`.
 */
export function errorCode(err: unknown): CommandErrorCode | null {
  return isCommandError(err) ? err.code : null;
}

/**
 * Extracts the human-readable detail string from either a structured `CommandError`,
 * a string, an `Error`, or any unknown rejection value without yielding `"[object Object]"`.
 */
export function errorMessage(err: unknown): string {
  if (isCommandError(err)) {
    return err.message;
  }
  if (typeof err === "string") {
    return err;
  }
  if (err instanceof Error) {
    return String(err);
  }
  if (
    err !== null &&
    typeof err === "object" &&
    "message" in err &&
    typeof (err as { message: unknown }).message === "string"
  ) {
    return (err as { message: string }).message;
  }
  return err == null ? "" : String(err);
}
