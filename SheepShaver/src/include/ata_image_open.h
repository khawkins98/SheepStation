/*
 *  ata_image_open.h - open an ATA disk image at boot, or stop the engine if it is in use.
 */
#ifndef ATA_IMAGE_OPEN_H
#define ATA_IMAGE_OPEN_H

class NewWorldMachine;

enum AtaDrive { ATA_DRIVE_MASTER, ATA_DRIVE_SLAVE };

/* Open `path` on `drive`. True: open. False: it could not be opened for some ordinary reason, and
 * the caller decides what to do. If something else is using the image this does not return: it
 * prints one `[ATA] IN-USE: holder=...` line and ends the engine with exit code 70. */
bool AtaImageOpenOrQuit(NewWorldMachine &machine, AtaDrive drive, const char *path);

/* What is using the image: "mac" (another engine has it open for writing), "macos" (macOS has it
 * attached as a disk), "self" (it is this machine's other drive) or "unknown". SheepStation reads
 * these words from the log (boot_admission.rs), so keep the two lists the same. */
const char *AtaImageHolder(const char *path);

#endif
