/**
 * Plain-language next steps for the commonest Start, Import Settings and media errors (#2574).
 *
 * Most error dialogs in this app are `showToast(\`Something failed: ${err}\`, "error")`: the
 * backend's sentence and an OK button. #2575 made every error dialog end with a standing
 * "Help → Create Bug Report…" line; this adds the specific next step where the cause is known.
 * Same two-layer rule as `shared/refusals.ts` and `shared/media-refusal.ts`: what happened and
 * what to do first, then the backend's exact words kept underneath, because a bug report or a
 * screenshot needs them.
 *
 * Each pattern below is a string the backend is known to produce today (cited per case). This
 * module never decides anything: it only words an error that already happened. A message that
 * matches nothing keeps a generic next step and its full text, so an unrecognised error is never
 * hidden or reinterpreted. What this does not establish: that a matched pattern is the ONLY cause
 * in play -- e.g. a missing disk can coexist with a missing engine; the first match wins.
 */
import { errorCode, errorMessage } from "./command-error.ts";
import { describeMediaRefusal } from "./media-refusal.ts";

export interface ExplainedError {
  /** What went wrong, in plain words, when the cause is recognised; null when it is not. */
  cause: string | null;
  /** What the user can do next. Always present. */
  nextStep: string;
  /** The backend's exact message. Never dropped. */
  mechanism: string;
}

/** describeMediaRefusal's fallback headline, i.e. "no specific refusal recognised". */
const UNRECOGNISED_MEDIA_HEADLINE = describeMediaRefusal("").headline;

function raw(err: unknown): string {
  return errorMessage(err).trim() || "No detail was reported.";
}

/** Why a Mac did not start (launch_vm / spawn_vm in src-tauri/src/main.rs). */
export function explainStartError(err: unknown): ExplainedError {
  const mechanism = raw(err);
  const code = errorCode(err);

  // emulator_locator.rs: "SheepShaver binary does not exist", "Cannot resolve SheepShaver
  // binary", "Configured SheepShaver binary is unavailable". main.ts keys emulatorUnavailable
  // on the same words, so the Library also shows Choose SheepShaver… beside this.
  if (code === "emulator_unavailable" || /SheepShaver binary/i.test(mechanism)) {
    return {
      cause: "SheepStation cannot find the SheepShaver emulator engine.",
      nextStep: "Choose SheepShaver… to point SheepStation at it, or open SheepStation → Settings… and use the built-in engine if this copy has one.",
      mechanism,
    };
  }
  // main.rs duplicate_launch_rejection: "'<id>' is already running".
  if (code === "already_running" || /is already running/i.test(mechanism)) {
    return {
      cause: "This Mac is already running.",
      nextStep: "Choose Open Mac in the Library to bring its window forward.",
      mechanism,
    };
  }
  // vm::lock_storage also reports ownership failures. Only a temporary refusal
  // warrants retry advice, and the message cannot identify the lock holder. One holder is this
  // Mac's own engine, when it outlived a SheepStation that ended without it.
  if (
    code === "storage_transition_active"
    || /Another storage transition is active or ownership cannot be validated: Resource temporarily unavailable/i.test(mechanism)
  ) {
    return {
      cause: "SheepStation could not reserve this Mac’s storage.",
      nextStep: "Wait for disk operations to finish. If an earlier run of this Mac is still open, shut it down or wait for it to close. Then choose Retry Start.",
      mechanism,
    };
  }
  // main.rs spawn_vm: "Cannot start: disk '<file>' is in use by '<other Mac>'".
  const inUse = mechanism.match(/disk '(.+?)' is in use by '(.+?)'/i);
  if (inUse) {
    return {
      cause: `Another Mac, “${inUse[2]}”, is using this Mac's disk “${inUse[1]}”.`,
      nextStep: `Shut down “${inUse[2]}”, then start this Mac again.`,
      mechanism,
    };
  }
  // main.rs spawn_vm: "This New World Mac is missing its installer ISO"; vm.rs: "This VM's
  // installer ISO is no longer available in its manifest".
  if (/installer ISO/i.test(mechanism) && /missing|no longer available/i.test(mechanism)) {
    return {
      cause: "SheepStation cannot find this Mac's installer disc image.",
      nextStep: "If you moved it, choose Locate Installer ISO… in the Library and show SheepStation where it is now.",
      mechanism,
    };
  }
  // vm.rs: "System disk is missing: <path>".
  if (/System disk is missing/i.test(mechanism)) {
    return {
      cause: "This Mac's system disk file is missing.",
      nextStep: "If you moved or renamed it, put it back where it was. Otherwise restore this Mac from a backup in Mac Settings → Storage & Recovery.",
      mechanism,
    };
  }
  // main.rs spawn_vm: "This New World Mac has no boot media."
  if (/has no boot media/i.test(mechanism)) {
    return {
      cause: "This Mac has no disc or disk to start from.",
      nextStep: "Choose one in Mac Settings → Drive 1 · System Disk.",
      mechanism,
    };
  }
  // Host capacity: vm.rs check_native_system_capacity ("Free space before ...") or an OS ENOSPC.
  if (/No space left on device|Free space before/i.test(mechanism)) {
    return {
      cause: "There is not enough free space on this computer.",
      nextStep: "Free up space on your startup disk (empty the Trash, or move large files elsewhere), then try again.",
      mechanism,
    };
  }
  // main.rs spawn_vm "Failed to launch SheepShaver: <io error>": macOS refusing to run it,
  // which with a downloaded copy is usually the quarantine flag the Library warns about.
  if (/Failed to launch SheepShaver/i.test(mechanism) && /not permitted|permission denied/i.test(mechanism)) {
    return {
      cause: "macOS did not allow SheepShaver to run.",
      nextStep: "If the Library shows a quarantine warning, choose Clear Quarantine, then try again.",
      mechanism,
    };
  }
  // Media preflight ("Native NewWorld preflight failed:\n<sheep stderr>") words its own refusals.
  // Only a refusal describeMediaRefusal RECOGNISES is used: its fallback headline talks about
  // installing Mac OS 9.2.2, which is wrong for an installed Mac that failed to start.
  if (/preflight failed/i.test(mechanism)) {
    const media = describeMediaRefusal(mechanism.replace(/^.*?preflight failed:\s*/is, ""));
    if (media.headline !== UNRECOGNISED_MEDIA_HEADLINE) {
      return { cause: media.headline, nextStep: media.guidance, mechanism };
    }
  }
  if (/Cannot read prefs/i.test(mechanism)) {
    return {
      cause: "This Mac's settings file (prefs) is missing or unreadable.",
      nextStep: "Open Mac Settings and save to recreate its settings file, or check the Mac folder in Finder.",
      mechanism,
    };
  }
  return {
    cause: null,
    nextStep: "Try starting it again. If it fails the same way, check this Mac's disks in Mac Settings → Drive 1 · System Disk.",
    mechanism,
  };
}

/** Why Import… could not read a SheepShaver preferences file (vm.rs import_from_prefs_file). */
export function explainImportSettingsError(err: unknown): ExplainedError {
  const mechanism = raw(err);
  // prefs.rs load_prefs: "Cannot read prefs: <io error>" -- a missing file, or a binary file
  // (a disk image chosen by mistake) that is not UTF-8 text.
  if (/Cannot read prefs/i.test(mechanism)) {
    return {
      cause: "SheepStation could not read that file as SheepShaver settings.",
      nextStep: "Import… takes the text file SheepShaver saves its settings in (usually .sheepshaver_prefs in your home folder). To bring a disk image instead, choose New Mac.",
      mechanism,
    };
  }
  if (/No space left on device/i.test(mechanism)) {
    return {
      cause: "There is not enough free space on this computer.",
      nextStep: "Free up space on your startup disk, then import again.",
      mechanism,
    };
  }
  return {
    cause: null,
    nextStep: "Check that the file is a SheepShaver preferences file, then try again.",
    mechanism,
  };
}

/** A refused boot medium or installer image: reuses the Boot Media step's wording. */
export function explainMediaError(err: unknown): ExplainedError {
  const media = describeMediaRefusal(err);
  return { cause: media.headline, nextStep: media.guidance, mechanism: media.mechanism };
}

/** Error-dialog text: the caller's lead, the cause and next step, then the exact message. */
export function explainedErrorText(lead: string, e: ExplainedError): string {
  return `${[lead, e.cause, e.nextStep].filter(Boolean).join(" ")}\n\n${e.mechanism}`;
}

/** The Library's launch-recovery banner text. It always carries the backend's exact message. */
export function startErrorBanner(lead: string, e: ExplainedError): string {
  return explainedErrorText(lead, e);
}

/**
 * The start-failure dialog. In the Library the banner already holds the exact message, so the
 * dialog keeps to the lead and next step; elsewhere (the Console) there is no banner, so the
 * dialog carries the message itself.
 */
export function startErrorDialog(lead: string, e: ExplainedError, includeMechanism: boolean): string {
  const text = [lead, e.cause, e.nextStep].filter(Boolean).join(" ");
  return includeMechanism ? `${text}\n\n${e.mechanism}` : text;
}
