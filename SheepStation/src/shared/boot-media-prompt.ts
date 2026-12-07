/**
 * What the wizard's Boot Media step says before a file is chosen (#2574).
 *
 * The old lines described the emulator ("attached as native read-only optical media") and a
 * partition table ("a writable bootable Apple_HFS partition and Apple_Driver_ATA"). They now say
 * what happens to the user's file, or what to choose, first. The partition rule is kept as a
 * muted detail because it is the actual admission rule `preflight_newworld_media` applies to an
 * imported disk, and a person whose disk is refused needs it.
 *
 * Plain markup with no interpolation, so there is nothing to escape.
 */
export function bootMediaPrompt(creating: boolean): string {
  if (creating) {
    return "SheepStation puts the installer in this Mac's CD drive, read-only. Your file is never changed.";
  }
  return `Choose a disk image that already has Mac OS 9.2.2 installed.
      <span class="media-status__detail">It needs a writable Mac OS partition that can start up (Apple_HFS) and Apple's ATA disk driver (Apple_Driver_ATA), as a disk prepared with Drive Setup has.</span>`;
}
