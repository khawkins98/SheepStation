/**
 * What a Mac lets you change while it is running.
 *
 * Derived from what the shipped hardware editors (`hardware-pages.ts` / `sections.ts`) actually
 * accept or lock while running:
 *   - `general`: Name and Notes are SheepStation metadata and apply live.
 *   - `memory`, `work-disk`, `optical`, `shared-folder`, `display`, `network`, `unclassic`,
 *     `advanced`: allow live media, additional shared folders, refresh-rate, CPU speed limit,
 *     next-start RAM staging, PDF converter, or Linux runtime actions while locking other edits.
 *   - `debug`: sets environment variables read at the next start (`next-start`).
 *   - `compatibility`, `pram`, `system-disk`, `storage`, `input`,
 *     `sound`: require the Mac to shut down first (`needs-shutdown`).
 */
export type SectionKey =
  | "general" | "storage" | "display" | "input" | "sound" | "network" | "advanced" | "debug"
  | "compatibility" | "memory" | "pram" | "system-disk" | "work-disk" | "optical" | "shared-folder"
  | "guest-services" | "unclassic";

/**
 * How much of a section is usable while its Mac runs.
 *
 * `next-start` is a distinct answer, not a shade of `needs-shutdown`: Diagnostics does NOT
 * disable itself while running. Its controls are editable and take effect at the next start.
 */
export type RunningAvailability = "live" | "partly-live" | "next-start" | "needs-shutdown";

const AVAILABILITY: Readonly<Record<SectionKey, RunningAvailability>> = {
  // Name and Notes are SheepStation metadata and apply immediately.
  general: "live",
  // Mac Memory stages for next start; Virtual Memory requires shutdown.
  memory: "partly-live",
  compatibility: "needs-shutdown",
  pram: "needs-shutdown",
  "system-disk": "needs-shutdown",
  "work-disk": "partly-live",
  optical: "partly-live",
  "guest-services": "live",
  // Additional shared folders can be mounted/removed live; primary Host folder & Clipboard require shutdown.
  "shared-folder": "partly-live",
  storage: "needs-shutdown",
  // Refresh Rate only.
  display: "partly-live",
  input: "needs-shutdown",
  sound: "needs-shutdown",
  // Open in Preview and host PDF converter install/remove apply live.
  network: "partly-live",
  // Installing the Linux runtime works live when no UnClassic Mac is running; removing it and per-Mac toggling need shutdown.
  unclassic: "partly-live",
  // CPU Speed Limit applies live; startup, architecture, reported clock, and expert settings require shutdown.
  advanced: "partly-live",
  // Environment variables read at the next start: editable now, effective later.
  debug: "next-start",
};

export function runningAvailability(section: SectionKey): RunningAvailability {
  return AVAILABILITY[section];
}

/**
 * What a section's state means, in the words the settings pane uses.
 *
 * Null for a section with nothing to explain: a note saying "all of this works" is noise.
 */
export function availabilityNote(section: SectionKey): string | null {
  switch (runningAvailability(section)) {
    case "live":
      return null;
    case "partly-live":
      return "Some of these need this Mac shut down first.";
    case "next-start":
      return "Changes here take effect the next time this Mac starts.";
    case "needs-shutdown":
      return "Shut this Mac down to change these.";
  }
}

/**
 * Which section the panel should show, given what the user last chose.
 *
 * Falls back to the first available section if `chosen` is absent (for example, `debug` when
 * expert mode is off), or null when `reachable` is empty.
 */
export function sectionToShow(
  chosen: string,
  reachable: readonly SectionKey[],
): SectionKey | null {
  if (reachable.includes(chosen as SectionKey)) return chosen as SectionKey;
  return reachable[0] ?? null;
}
