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

export const UPDATE_STEPS = "Open the Sheep Updates disc in Finder. Copy the entire Sheep Updates folder to the Mac OS desktop without replacing an existing copy. Keep SheepPkg and Packages beside Sheep Update. For upgrades, back up your existing folder and preserve Installed. Double-click the copied Sheep Update. Click Update Now, select applications and click Install.";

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
        <strong role="status">${service.runtime ? "Runtime installers" : service.updates ? "Sheep Updates" : service.depot ? "Sheep Depot" : "Off"}</strong></div>
      ${service.runtime ? `<p>${RUNTIME_STEPS}</p>
        <button class="btn btn-secondary" data-action="guest-runtime-eject">Eject Runtime Disc</button>`
      : service.updates ? `<p>${UPDATE_STEPS}</p>
        <button class="btn btn-secondary" data-action="guest-updates-eject">Eject Sheep Updates</button>`
      : service.depot ? `<p>In SheepFetch, press ⌘H to open the disc. Download a release, then open SheepPkg and press ⌘H to review it.</p>
        <button class="btn btn-secondary" data-action="guest-depot-eject">Eject Depot</button>`
      : `<p>${service.unclassic_disk_attached
          ? "UnClassic is using the second disk slot for this run. Shut down and turn off UnClassic in Mac Settings → UnClassic to insert Guest Services discs."
          : "Choose a trusted local disc. Every app in this guest can read it until ejected or shut down."}</p>
        <button class="btn btn-secondary" data-action="guest-updates-insert" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Sheep Updates…</button>
        ${service.private_updates ? `<p>Verify the private disc against the configured SHA-256 before inserting it. Download replaces the cached copy only after verification.</p>
        <button class="btn btn-secondary" data-action="guest-updates-download" ${service.unclassic_disk_attached ? "disabled" : ""}>Download and Insert</button>
        <button class="btn btn-secondary" data-action="guest-updates-cached" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Cached Copy</button>` : ""}
        <button class="btn btn-secondary" data-action="guest-runtime-insert" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Runtime Installers…</button>
        <button class="btn btn-secondary" data-action="guest-depot-insert" ${service.unclassic_disk_attached ? "disabled" : ""}>Insert Depot…</button>`}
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
