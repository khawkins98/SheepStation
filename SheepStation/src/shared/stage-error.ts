/**
 * Turns a `sheep stage` / `sheep catalog resolve` failure into a sentence a person who has never
 * opened a terminal can act on.
 *
 * The CLI's errors are written for the person debugging the CLI: internal classifier decision
 * trees, a Homebrew install command, 64-character hashes, an internal command name. None of that
 * is wrong to *log*, but today it is the entire toast -- the user-advocate report's #4. This
 * module recognizes the handful of failure shapes the CLI is known to produce and maps each to a
 * headline plus an optional detail sentence; anything unrecognized still gets the CLI prefix
 * stripped, so a GUI toast never opens with the word "sheep".
 *
 * Deliberately does not touch the CLI's wording -- that lives in `SheepShaver/tools/sheep` /
 * `software_stage.py` / `catalog.py`, out of this module's reach. A failure shape added there
 * without a matching case here still degrades safely to the stripped-prefix fallback.
 */

import { errorMessage } from "./command-error.ts";

export interface HumanizedError {
  /** The one sentence a toast headline should show. */
  headline: string;
  /** An optional second sentence -- what the user can do about it, or extra detail worth keeping. */
  detail?: string;
}

const CLI_PREFIX = /^(?:sheep\s+(?:stage|catalog resolve\s*\S*|catalog list)|(?:sheep\s+)?classic-software\s+[^\s:]+)\s*:\s*/i;

function stripCliPrefix(message: string): string {
  return message.replace(CLI_PREFIX, "").trim();
}

export function humanizeStageError(rawMessage: unknown): HumanizedError {
  const message = stripCliPrefix(errorMessage(rawMessage));

  if (/(?:cannot read|malformed) catalogue manifest/i.test(message)) {
    return {
      headline: "SheepStation can't load the software catalogue right now.",
      detail: message,
    };
  }

  const unsupported = message.match(/unsupported input:\s*(.+?)\s+is neither mountable media/i);
  if (unsupported) {
    return {
      headline: `SheepStation can't open "${unsupported[1]}".`,
      detail: "Drop a classic Mac disc image (.iso, .toast, .cdr), an archive " +
        "(.sit, .hqx, .zip, .sea, .bin, .cpt), or a folder of Mac files.",
    };
  }

  // `sheep stage` refuses a file named like a disc image that it cannot read (an old DiskCopy
  // `.img`, a damaged ISO) instead of wrapping it as a file; the parenthesised reader detail
  // stays in `detail` for bug reports.
  const unreadableImage = message.match(
    /unsupported input:\s*(.+?)\s+is not a disc image SheepStation can read\s*(?:\((.*)\))?/i,
  );
  if (unreadableImage) {
    return {
      headline: `SheepStation can't read the disc image "${unreadableImage[1]}".`,
      detail: "It may be an older DiskCopy or NDIF image, or damaged. Convert it to a standard " +
        "image (for example with Disk Utility or DiskCopy 6.3) and try again." +
        (unreadableImage[2] ? ` (${unreadableImage[2]})` : ""),
    };
  }

  if (/required host tool not found/i.test(message)) {
    return {
      headline: "SheepStation is missing a helper tool it needs to open this kind of file.",
      detail: "This is normally set up once, automatically -- reinstalling SheepStation usually " +
        "fixes it. If it keeps happening, ask for help finishing setup.",
    };
  }

  if (/checksum mismatch/i.test(message)) {
    return {
      headline: "The download didn't match what was expected, so it was discarded.",
      detail: "Try again -- if it keeps happening, the file at the source may have changed.",
    };
  }

  if (/download failed/i.test(message) || /urlopen error/i.test(message)) {
    return {
      headline: "Couldn't reach the source to download this title.",
      detail: "Check your internet connection and try again.",
    };
  }

  if (/^native-hfsplus:/i.test(message) || /native HFS\+ staging failed/i.test(message)) {
    return {
      headline: "Couldn't prepare a Mac-readable disc from this file.",
    };
  }

  const macRomanEncode = message.match(
    /^'(.+?)' contains a character classic Mac OS cannot represent/i,
  );
  if (macRomanEncode) {
    return {
      headline: `"${macRomanEncode[1]}" has a character classic Mac OS can't display.`,
      detail: "Classic Mac OS discs can only use its old MacRoman text encoding -- no emoji, " +
        "no East Asian text, and some symbols don't survive. Rename the file or folder using " +
        "plain Western letters, numbers, and punctuation, then try again.",
    };
  }

  // The drive is occupied by the removable disk. Reported live: the raw refusal reached a user
  // as "Disconnect the managed Exchange Disk before inserting a disc; both use device 1" --
  // three implementation nouns, and it named the disk "Exchange Disk" while the window beside
  // it called the same disk "Removable Disk". It also kept appearing after ejecting a DISC,
  // which is the wrong object: ejecting a disc does not disconnect the removable disk.
  //
  // Wording matches `shared/refusals.ts` -- the same refusal is shown in the status bar and the
  // Optical Drive menu -- so a user meets one sentence rather than three descriptions.
  if (/device 1/i.test(message) || /exchange disk before inserting/i.test(message)) {
    return {
      headline: "The removable disk is in the drive.",
      detail: "Disconnect it while this Mac is stopped, and you can put a disc in instead. " +
        "A disc and a removable disk share one connection.",
    };
  }

  return { headline: message };
}
