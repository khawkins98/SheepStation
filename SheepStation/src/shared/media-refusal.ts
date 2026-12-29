import { errorMessage } from "./command-error.ts";
import { formatGiB } from "./format.ts";
import type { ImportPlan } from "./ipc-types.ts";
import { projectFileUrl } from "./project-links.ts";

/**
 * Turns a refused Mac OS 9.2.2 boot-media check into words a first-time user can act on.
 *
 * Technical: `preflight_newworld_media` surfaces `sheep rom-from-media` stderr verbatim
 * (SheepShaver/tools/sheeplib/rom_media.py and rom-from-media.py), plus the host-capacity
 * refusal from `check_native_system_capacity` in core/src/vm.rs. Those strings name MD5s,
 * NanoKernel families ("v02.28"), HFS signatures and "blessed System Folder".
 *
 * Plain: someone who picked a Mac OS 8.6 CD, a game disc or a half-downloaded file was told
 * "Unsupported or ambiguous NewWorld ROM (MD5 ...)" and nothing about what to choose instead.
 *
 * Same two-layer rule as shared/refusals.ts: a plain consequence plus guidance, and the exact
 * mechanism kept underneath. **The mechanism is never dropped** -- it is what a bug report or a
 * screenshot needs. This module does not decide admission; it only words a refusal the backend
 * already made, so an unrecognised message still renders (generic headline, raw detail) rather
 * than being hidden or reinterpreted.
 */

/** Public page that names the accepted installer image and how to check or image one. */
export const INSTALLER_MEDIA_GUIDE_URL = projectFileUrl("docs/INSTALLER-MEDIA.md");

export interface MediaRefusal {
  /** What went wrong, in one sentence, with no implementation nouns. */
  headline: string;
  /** What to do next. */
  guidance: string;
  /** The backend's exact message, with the CLI prefix stripped. Never empty. */
  mechanism: string;
  /** True when the installer guide link is the useful next step. */
  linkGuide: boolean;
}

const CLI_PREFIX = /^sheep\s+[a-z-]+(?:\s+[a-z-]+)?\s*:\s*/i;

const WANT_922 =
  "Choose the universal Mac OS 9.2.2 install CD image (.iso, .toast, .cdr or .dmg).";

export function describeMediaRefusal(raw: unknown, context: "installer" | "import" = "installer"): MediaRefusal {
  const mechanism = errorMessage(raw).replace(CLI_PREFIX, "").trim() || "No detail was reported.";

  // Import checks describe a readable original and a future managed copy. Installer
  // advice would misidentify both the user's task and a host permission failure.
  if (context === "import") {
    if (/ROM discovery requires one unambiguous Apple_HFS boot partition/i.test(mechanism)) {
      return {
        headline: "SheepStation couldn't identify a single startup partition for this system disk.",
        guidance: "Choose a system disk image with one Mac OS partition, or open “Advanced: use a different ROM” and choose a supported ROM file for this system.",
        mechanism,
        linkGuide: false,
      };
    }
    if (/import source must have an unlocked ATA\/APM system partition/i.test(mechanism)) {
      return {
        headline: "This disk image needs an unlocked system partition.",
        guidance: "Choose an ATA disk image with a writable Mac OS partition. The original file has not been changed.",
        mechanism,
        linkGuide: false,
      };
    }
    const capacity = /Free space.*before importing|free, and copying this disk can need/i.test(mechanism);
    return {
      headline: capacity ? "There is not enough free space to copy this system disk."
        : "SheepStation couldn't finish checking this system disk for import.",
      guidance: capacity ? "Free up space on this computer, then try importing again."
        : "The original file has not been changed. Check the detail below before retrying; SheepStation needs to read the source and create a writable copy in its library.",
      mechanism,
      linkGuide: false,
    };
  }

  // Launcher setup can fail after ROM discovery succeeded. Keep those failures separate
  // from media refusals so a valid installer does not send the user hunting for another ISO.
  if (/timed out resolving profile|could not resolve profile|launcher runtime not found|Failed to run native NewWorld preflight/i.test(mechanism)) {
    return {
      headline: "SheepStation couldn't finish checking launch prerequisites.",
      guidance: "Your installer file may be fine. Choose it again to retry. If this keeps happening, reopen SheepStation and include the detail below in a bug report.",
      mechanism,
      linkGuide: false,
    };
  }

  // rom_media._identity / identify: the disc boots, but its Mac OS ROM is not one the fresh
  // 9.2.2 flow admits (e.g. another Mac OS version, a machine-specific restore CD, or an
  // unrecognized modified build; docs/INSTALLER-MEDIA.md).
  if (/Unsupported or ambiguous NewWorld ROM|Unsupported installer ROM|not yet qualified for/i.test(mechanism)) {
    return {
      headline: "This disc image is not a supported Mac OS 9.2.2 installer.",
      guidance:
        "Its Mac OS ROM is an unsupported or older version, which usually means another Mac OS release "
        + "(such as 8.6, 9.0.4, 9.1 or 9.2.1), a CD made for one specific Mac model, or an unrecognized "
        + `modified build. ${WANT_922}`,
      mechanism,
      linkGuide: true,
    };
  }

  // rom_media._one and rom-from-media._find_rom: readable Mac volume, but nothing to start from.
  if (/no blessed System Folder|tbxi|chrp|Only NewWorld media carries/i.test(mechanism)) {
    return {
      headline: "This disc image can't start a Mac by itself.",
      guidance:
        "It has no Mac OS System Folder that SheepStation can start, so it is probably an "
        + "application or game disc. "
        + `${WANT_922} You can insert other discs once Mac OS is installed.`,
      mechanism,
      linkGuide: true,
    };
  }

  // A file that changed under the reader: usually still downloading or copying.
  if (/media changed|changed during/i.test(mechanism)) {
    return {
      headline: "The file changed while SheepStation was checking it.",
      guidance: "If it is still downloading or copying, wait until that finishes, then choose it again.",
      mechanism,
      linkGuide: false,
    };
  }

  // vm.rs check_native_system_capacity (new disk) and the import plan's capacity refusal.
  if (/Free space(?:\s+or choose a smaller disk)?\s+before (?:creating this Mac|importing)/i.test(mechanism)) {
    return {
      headline: "There is not enough free space on this computer for a new Mac.",
      guidance:
        "Free up space on your startup disk (empty the Trash, or move large files elsewhere), "
        + "then try again.",
      mechanism,
      linkGuide: false,
    };
  }

  // vm.rs available_space: host storage inspection failed; do not blame the user's installer file.
  if (/Could not measure available storage/i.test(mechanism)) {
    return {
      headline: "SheepStation couldn't check free storage on this Mac.",
      guidance:
        "Your installer file may be fine, but SheepStation could not inspect free space in its "
        + "library folder. Check folder permissions and try again.",
      mechanism,
      linkGuide: false,
    };
  }

  // rom_media.extract: archive magic bytes (ZIP, 7z, RAR, StuffIt, tar, gzip, bzip2, XZ).
  // Users often download a Mac OS 9.2.2 CD wrapped in a .zip or .7z and pick it directly.
  if (/\barchive,\s+not a disk image\b/i.test(mechanism)) {
    const isTar = /\btar archive\b/i.test(mechanism);
    return {
      headline: isTar
        ? "This file is an archive, not a disc image."
        : "This file is a compressed archive, not a disc image.",
      guidance:
        "Extract the archive first (double-click it in Finder, or use an archive utility for .7z, .rar or .sit files), "
        + "then choose the Mac OS 9.2.2 disc image inside (.iso, .toast, .cdr or .dmg).",
      mechanism,
      linkGuide: true,
    };
  }

  // HFS/HFS+/partition-map read failures: not a Mac disc image, damaged, or a format we cannot read.
  if (/Cannot read the boot media|HFS|partition map|whole-sector|Apple_HFS/i.test(mechanism)) {
    return {
      headline: "SheepStation couldn't read this file as a Mac OS install disc.",
      guidance:
        "It may be a different kind of file, an incomplete download, or a damaged image. "
        + WANT_922,
      mechanism,
      linkGuide: true,
    };
  }

  return {
    headline: "SheepStation can't use this file to install Mac OS 9.2.2.",
    guidance: WANT_922,
    mechanism,
    linkGuide: true,
  };
}

/** The refusal for an import that does not fit. Beside the pattern above that recognises it. */
export function importRefusal(plan: Pick<ImportPlan, "availableBytes" | "worstCaseAdditionalBytes" | "safetyHeadroomBytes">): string {
  return `Import refused: this computer has ${formatGiB(plan.availableBytes)} free, and copying this disk can need ${formatGiB(plan.worstCaseAdditionalBytes + plan.safetyHeadroomBytes)}.`;
}
