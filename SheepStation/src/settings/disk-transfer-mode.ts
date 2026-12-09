/** NewWorld KeyLargo ATA/ATAPI disk bus transfer mode (`disk_transfer_mode` manifest setting).
 *  Absent (`auto`) defers to the emulator's defaults; explicit modes let users choose between
 *  full DMA (hard disk + CD-ROM), mixed CD-ROM DMA / hard-disk PIO, or pure PIO compatibility. */
import { escapeAttr } from "../shared/escape.ts";

export type DiskTransferMode = "auto" | "dma" | "cd-dma" | "pio";

export const DISK_TRANSFER_MODE_OPTIONS: ReadonlyArray<readonly [DiskTransferMode, string]> = [
  ["auto", "Automatic (emulator default)"],
  ["dma", "DMA — Hard disk & CD-ROM (fastest)"],
  ["cd-dma", "Mixed — CD-ROM DMA, Hard disk PIO"],
  ["pio", "PIO — Hard disk & CD-ROM (compatibility)"],
];

const VALID_MODES = new Set<string>(DISK_TRANSFER_MODE_OPTIONS.map(([value]) => value));

export function normalizeDiskTransferMode(raw: string | null | undefined): DiskTransferMode {
  const trimmed = (raw ?? "").trim();
  return VALID_MODES.has(trimmed) ? (trimmed as DiskTransferMode) : "auto";
}

export function renderDiskTransferModeControls(
  rawMode: string | null | undefined,
  isRunning: boolean,
): string {
  const current = normalizeDiskTransferMode(rawMode);
  const disabled = isRunning ? "disabled" : "";
  return `
      <div class="form-group">
        <label for="setting-disk-transfer-mode">Disk Transfer Mode</label>
        <select class="input" id="setting-disk-transfer-mode" ${disabled}>
          ${DISK_TRANSFER_MODE_OPTIONS.map(([value, label]) =>
            `<option value="${escapeAttr(value)}" ${current === value ? "selected" : ""}>${label}</option>`,
          ).join("")}
        </select>
        <p class="ss-text-muted">Controls whether the KeyLargo ATA/ATAPI bus uses Multiword DMA (DBDMA) or legacy Programmed I/O (PIO) for hard drives and CD-ROMs. DMA dramatically lowers CPU and interrupt overhead on Apple Drive Setup disks; choose Mixed or PIO only for troubleshooting. Takes effect on the next start.</p>
      </div>`;
}
