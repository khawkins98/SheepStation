/**
 * What a proposed new name for a Mac resolves to.
 *
 * Extracted so the rule is testable without a DOM. The rule is small but the failure it
 * prevents is not: an empty name leaves a Mac with nothing to identify it in a list whose
 * entire job is telling Macs apart, and the old inline field accepted one.
 */
export type RenameOutcome =
  | { action: "rename"; name: string }
  | { action: "keep"; reason: "unchanged" | "empty" };

export function renameOutcome(current: string, proposed: string): RenameOutcome {
  const name = proposed.trim();
  if (!name) return { action: "keep", reason: "empty" };
  if (name === current) return { action: "keep", reason: "unchanged" };
  return { action: "rename", name };
}
