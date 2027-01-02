import { escapeHtml } from "../shared/escape.ts";

export interface DiskService {
  token: string;
  ready: boolean;
  mode: "off" | "info" | "info+export";
  report: string | null;
  depot: boolean;
  updates: boolean;
  runtime: boolean;
  unclassic_disk_attached?: boolean;
  private_updates?: boolean;
}

export const UPDATE_STEPS = "In Finder, copy the entire Sheep Updates folder from the disc to the Mac OS desktop, then open Sheep Update from that copy. Keep SheepPkg and Packages beside Sheep Update. Keep any existing copy. For upgrades, back up your existing folder and preserve Installed. Click Update Now, select applications and click Install.";

export const RUNTIME_STEPS = "Open SystemProfile on the System Profile disc or in Sheep Workshop → System Updates. Choose Check. Back up before changes. Update CarbonLib and Open Installer are separate choices. Review Apple’s license, destination and restart request yourself.";

const modes = { off: "Off", info: "Disk info", "info+export": "Info and reports" };

export function diskSummary(service: DiskService | null | undefined, running: boolean) {
  if (!running) return "Off";
  if (service === undefined) return "Checking…";
  if (!service) return "Unavailable";
  if (!service.ready) return "Waiting for engine";
  if (service.runtime) return service.mode === "off" ? "Runtimes" : "Disk + Runtimes";
  if (service.updates) return service.mode === "off" ? "Updates" : "Disk + Updates";
  return service.depot ? service.mode === "off" ? "Depot" : "Disk + Depot" : modes[service.mode];
}

export function renderSheepAppsEntry(
  service: DiskService | null,
  running: boolean,
  driveOccupied: boolean,
): string {
  let note = "Start this Mac to insert the Sheep Apps disc.";
  let button = "";
  if (service?.updates) {
    note = UPDATE_STEPS;
  } else if (running) {
    if (driveOccupied || service?.unclassic_disk_attached) {
      note = "Free the CD/DVD drive before inserting Sheep Apps.";
    } else if (!service?.ready) {
      note = "Use an installed Mac OS 9.2.2 guest with Shared Folders disconnected.";
    } else if (service.private_updates) {
      note = "SheepStation verifies the Sheep Apps disc before inserting it.";
      button = '<button type="button" class="btn btn-secondary btn-sm" data-catalog-sheep-apps="download">Download and Insert Sheep Apps</button>';
    } else {
      note = "Choose a trusted Sheep Updates disc in Guest Services.";
      button = '<button type="button" class="btn btn-secondary btn-sm" data-catalog-sheep-apps="settings">Open Guest Services</button>';
    }
  }

  return `<section class="catalog-list__item" aria-labelledby="catalog-sheep-apps-heading">
    <div class="catalog-list__info">
      <strong id="catalog-sheep-apps-heading">Sheep Apps</strong>
      <p class="catalog-list__notes">Includes CueSheet and SheepDisk.</p>
      <p class="catalog-list__notes">${note}</p>
    </div>
    ${button}
  </section>`;
}

export function renderGuestServices(service: DiskService | null | undefined, running: boolean) {
  const active = running && service?.ready;
  const summary = diskSummary(service, running);
  return `<section class="settings-editor-group guest-services">
    <div class="settings-editor-group__heading"><h3>SheepDisk access</h3>
      <strong role="status">${active ? modes[service.mode] : summary}</strong></div>
    ${active ? `
      <p>Access applies to every app on this guest until you turn it off or restart the Mac.</p>
      <div role="group" aria-label="SheepDisk access" class="guest-services__choices">
        ${Object.entries(modes).map(([key, label]) => `<button class="btn ${service.mode === key ? "btn-primary" : "btn-secondary"}"
          aria-pressed="${service.mode === key}" data-action="guest-disk-access" data-mode="${key}">${label}</button>`).join("")}
      </div>
      <p class="ss-text-muted">Disk info lets SheepDisk check primary disk capacity and write access with ⌘I. Info and reports also lets the guest send one text report at a time with ⌘H.</p>`
      : `<p>Start an installed Mac OS 9.2.2 Mac with separate disks, a compatible engine and Shared Folders disconnected.</p>`}
    </section>
    ${active ? `<section class="settings-editor-group guest-services">
      <div class="settings-editor-group__heading"><h3>Software delivery</h3>
        <strong role="status">${service.runtime ? "Runtime installers" : service.updates ? "SheepStation Disc" : service.depot ? "Sheep Depot" : "Off"}</strong></div>
      ${service.runtime ? `<p>${RUNTIME_STEPS}</p>
        <button class="btn btn-secondary" data-action="guest-runtime-eject">Eject Runtime Disc</button>`
      : service.updates ? `<p>${UPDATE_STEPS}</p>
        <button class="btn btn-secondary" data-action="guest-updates-eject">Eject SheepStation Disc</button>`
      : service.depot ? `<p>In SheepFetch, press ⌘H to open the disc. Download a release, then open SheepPkg and press ⌘H to review it.</p>
        <button class="btn btn-secondary" data-action="guest-depot-eject">Eject Depot</button>`
      : `<p>${service.unclassic_disk_attached
          ? "UnClassic is using the second disk slot for this run. Shut down and turn off UnClassic in Mac Settings → UnClassic to insert Guest Services discs."
          : "Choose a trusted local disc. Every app in this guest can read it until ejected or shut down."}</p>
        ${service.private_updates ? `<p>SheepStation verifies the Sheep Apps disc before inserting it.</p>
        <div class="guest-services__choices">
        <button class="btn btn-primary" data-action="guest-updates-download" ${service.unclassic_disk_attached ? "disabled" : ""}>Download and Insert Sheep Apps</button>
        <button class="btn btn-secondary" data-action="guest-updates-cached" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Cached Copy</button>
        </div>` : ""}
        <div class="guest-services__choices">
        <button class="btn btn-secondary" data-action="guest-updates-insert" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert SheepStation Disc…</button>
        <button class="btn btn-secondary" data-action="guest-runtime-insert" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Runtime Installers…</button>
        <button class="btn btn-secondary" data-action="guest-depot-insert" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Depot…</button>
        </div>`}
      <p class="ss-text-muted">Separate from SheepDisk access. The guest cannot request host downloads. Review each installation inside Mac OS.</p>
    </section>` : ""}
    <section class="settings-editor-group guest-services">
      <div class="settings-editor-group__heading"><h3>Report inbox</h3></div>
      ${active && service.report ? `
        <p>SheepDisk.txt is ready. Treat its contents as guest supplied. If you shut down before saving, the report stays here.</p>
        <code>${escapeHtml(service.report)}</code>
        <button class="btn btn-secondary" data-action="guest-disk-save">Save Report…</button>`
        : '<p class="ss-text-muted">No report waiting in this session.</p>'}
      <p class="ss-text-muted">You choose the destination on this Mac. The guest cannot browse that folder. Existing files are kept.</p>
    </section>`;
}
