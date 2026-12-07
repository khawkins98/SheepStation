/**
 * "Initialize the new disk with Drive Setup" guidance (#2640, #2641; corrected by #2647).
 *
 * A Fresh Install whose disk could not be pre-formatted gives Mac OS 9.2.2 a fully blank system
 * disk: no partition map, no driver, no volume. Mac OS does NOT prompt for that disk. The
 * maintainer's 2026-10-26 dogfood boot and two headless boots (CD-named and rollback bootpath)
 * all reached the installer Finder with no "This disk is unreadable ... Initialize?" dialog,
 * while Drive Setup listed the disk as `<not initialized>` on ATA bus 0 ID 1. Earlier copy
 * promised that prompt; it comes from the legacy combined-disk path, whose grafted target already
 * carries a partition map, not from a blank disk. So the copy names the one confirmed path,
 * Drive Setup, rather than a dialog the user will wait for in vain.
 *
 * Since #2640 a Fresh Install normally gets a disk pre-formatted from the user's own installer, so
 * no initialization is needed. The guidance is then only for the fallback: SheepStation records
 * `system_disk_format`, and anything but "preformatted" (including Macs made before #2640, which
 * have no record) keeps the guidance.
 *
 * The notice shows only while the Mac's install phase is "installer" and the disk is a new blank
 * one (not an imported system disk). It does NOT prove the disk is still blank: the phase stays
 * "installer" until the user finishes installing, so a user who already initialised it and is
 * mid-install still sees it until they dismiss it. Dismissal is remembered per Mac.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";

/** The maintainer-confirmed steps, verbatim (#2647). Tests pin this exact sentence. */
export const DRIVE_SETUP_STEPS =
  "Open the Mac OS 9.2.2 CD → Utilities → Drive Setup, select the <not initialized> drive and click Initialize.";

export const INITIALIZE_REVIEW_LINE =
  `Initialize this new disk before installing: ${DRIVE_SETUP_STEPS}`;

export const INITIALIZE_NOTICE_WHY =
  "The new disk starts blank, and Mac OS does not offer to initialize it on its own.";

const KEY_PREFIX = "siliconsheep.initializeNoticeDismissed.";

/** Review-line status for the new system disk: what the wizard expects to create (#2640). */
export function freshDiskReviewStatus(preformatReady: boolean | null): string {
  return preformatReady ? "(ready to install)" : "(unformatted)";
}

export function initializeNoticeKey(vmId: string): string {
  return KEY_PREFIX + vmId;
}

export interface InitializeNoticeInput {
  phase: string | null | undefined;
  imported: boolean;
  /** The Mac's recorded `system_disk_format` (#2640). */
  diskFormat?: string | null;
  running: boolean;
  dismissed: boolean;
}

export function shouldShowInitializeNotice(input: InitializeNoticeInput): boolean {
  return input.phase === "installer" && !input.imported && input.diskFormat !== "preformatted"
    && input.running && !input.dismissed;
}

export function renderInitializeNotice(vmId: string): string {
  return `
    <div class="console-initialize-notice" role="status" data-initialize-notice>
      <p><strong>${escapeHtml(INITIALIZE_REVIEW_LINE)}</strong> ${escapeHtml(INITIALIZE_NOTICE_WHY)}</p>
      <button class="btn btn-secondary btn-sm" data-action="dismiss-initialize-notice" data-id="${escapeAttr(vmId)}">Got it</button>
    </div>`;
}
