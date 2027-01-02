import { OS93_DISC_GUIDANCE, OS93_EJECT_FALLBACK, os93DiscLabel, usesOs93SetupCd, needsOs93RetryCd, OS93_STEPS } from "../shared/os93-setup.ts";
/**
 * Hardware editors rendered directly or via `hardware-pages.ts`: Disks & CDs, Display,
 * Network, Input, Audio, Advanced, Diagnostics.
 *
 * A pure function of its arguments — it emits strings and reads no module state of its own.
 * Verified before the move rather than assumed: it contains no reference to `vms`, `selectedVmId`,
 * `wizardState`, `currentView`, `runningVmIds`, `render()` or `handleAction()`. (Two apparent
 * matches for `render` and `View` are prose inside help text and the label "View Logs".)
 *
 * Its two reads of Library state — the in-flight media check and the per-VM backup list — and its
 * one read of per-VM debug environment variables are passed in as a context object, so this module
 * has no path back into the window that renders it. Moved out of main.ts (#814).
 */
import { renderDisclosure } from "../shared/disclosure.ts";
import { settingsEditorGroup, settingsHelpButton } from "./context-help.ts";
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import {
  currentGraphicsAdapter,
  graphicsAdapterRecordConflict,
  offersSheepStationAdapter,
} from "../shared/graphics-start-choice.ts";
import { refusalText } from "../shared/refusals.ts";
import { formatGiB } from "../shared/format.ts";
import type {
  DiskBackup,
  GuestVmRuntimeStatus,
  HostMediaDevicesSnapshot,
  MachineCapabilityStatus,
  MachineTypeStatus,
  McpControlStatus,
  VmPoliciesDto,
  VmProfile,
} from "../shared/ipc-types.ts";
import { hasPersistentNewWorldDisk, newWorldInstallPhase } from "../shared/vm-state.ts";
import {
  followWindowSizeOn,
  graphicsAdapterDisplayPolicy,
  hardwareCursorOn,
  videoModeListPolicy,
} from "./pref-policy.ts";
import { getPref, getPrefs } from "./prefs-cache.ts";
import { releaseChord } from "../shared/release-chord.ts";
import { guestVmChoice } from "./guest-vm-choice.ts";
import { renderCpuSpeedControls } from "./cpu-speed.ts";
import { renderCpuClockControls } from "./cpu-clock.ts";
import { renderDiskTransferModeControls } from "./disk-transfer-mode.ts";
import { renderSystemArchitectureGroup } from "./system-architecture.ts";
import {
  guestToolsInstallSummary,
  guestToolsNotes,
  guestToolsReadiness,
  guestToolsUpdateCue,
  type GuestToolsStatus,
} from "../shared/guest-tools.ts";
import {
  volumeActionControls,
  volumeRowSummary,
  volumesNeedRestartNote,
  type WritableVolumesStatus,
} from "../shared/writable-volumes.ts";
import type { UnclassicView } from "./unclassic.ts";

/** Library state the sections need to read, passed in rather than imported. */
export interface SettingsRenderContext {
  diskService?: import("./guest-services.ts").DiskService | null;
  /** Focused hardware pages share existing actions and runtime locks; the legacy
   * combined renderer remains available to older callers and its contract tests. */
  storageScope?: "system" | "work" | "recovery";
  /** Active MCP control lease status for this Mac, if any. */
  mcpControlStatus?: McpControlStatus | null;
  /** Whether developer-facing controls are shown. App-level, owned by the backend. */
  developerTools: boolean;
  mediaCheck: { vmId: string; state: "checking" | "valid" | "error"; detail: string } | null;
  backups: Map<string, DiskBackup[]>;
  debugEnvVars: (vmId: string) => Record<string, string>;
  /**
   * The human title for a staged disc's cache path -- the same lookup the Console and Inspector
   * use (see `shared/disc-titles.ts`), passed in rather than imported so this module keeps reading
   * no state of its own. Without this, the Optical Drive row was the one surface still showing the
   * raw `<64-hex>.img` cache path after every other surface was fixed to show the disc's title.
   */
  discLabelFor: (path: string) => string;
  /**
   * This Mac's writable volumes (#1012), as the last poll of `get_writable_volumes`
   * saw them, or null before the first poll answers. Passed in for the same reason as
   * everything else here: the section stays a pure function of its arguments.
   */
  writableVolumes: WritableVolumesStatus | null;
  /** Live supervisor state for the current run, absent when this Mac is stopped. */
  guestVmRuntimeStatus?: GuestVmRuntimeStatus | null;
  /**
   * Whether the engine SheepStation launches was built with SheepSSL (#3725), from the
   * `sheepssl` field of `check_emulator_status`. `undefined`/`null` means not checked yet; the
   * setting stays disabled until the answer is `true`, so it never looks like it works on an
   * engine that would print `[SHEEPSSL] state=off reason=not-built`.
   */
  sheepsslEngine?: boolean | null;
  /**
   * Whether that engine turns SheepSSL on for a Mac left on Automatic (#3757), from
   * `sheepsslAutomaticOn` (the engine's `SheepSSL-Auto/on` marker). Absent reads as off.
   */
  sheepsslAutomaticOn?: boolean;
  /**
   * Whether that engine reads the per-Mac `sheepssl_simplify` pref (#47), from
   * `sheepsslSimplify` (the engine's `sheepssl-simplify` capability marker). `undefined`/`null`
   * means not checked yet; "Simplify modern web pages" stays disabled until it is `true`.
   */
  sheepsslSimplifyEngine?: boolean | null;
  /** Whether that engine simplifies pages for a Mac left on Automatic (#47). Absent reads as off. */
  sheepsslSimplifyAutomaticOn?: boolean;
  /** Whether the engine carries the in-process PDF printer capability marker (Issue #13). */
  printerEngine?: boolean | null;
  /** Whether Ghostscript (`gs`) is available on this host for PDF conversion. */
  ghostscriptAvailable?: boolean | null;
  /** Host microphone/camera permissions & devices (read-only AVFoundation query). */
  hostMediaDevices?: HostMediaDevicesSnapshot | null;
  /** Where Ghostscript was found: `"system"`, `"managed"`, or `"none"`. */
  ghostscriptSource?: string | null;
  /** Whether SheepStation's managed Ghostscript converter is installed on disk. */
  ghostscriptManagedInstalled?: boolean;
  /** Whether the bundled converter manifest has a pinned download for this host. */
  ghostscriptInstallerAvailable?: boolean;
  /** Version of the installed or available standalone Ghostscript converter. */
  ghostscriptVersion?: string;
  /** Expected download size in bytes for the standalone Ghostscript converter archive. */
  ghostscriptInstallerBytes?: number;
  /** Whether a PDF converter install or removal is currently in progress. */
  pdfConverterBusy?: "install" | "remove" | null;
  /** Default host directory where finished PDFs/PS files are saved. */
  defaultPrinterDir?: string;
  /** `guest_tools_status` for this Mac (#3757); `undefined`/`null` means not checked yet. */
  guestTools?: GuestToolsStatus | null;
  /** Resolved Machine type state (`configured`, `effectiveNextStart`, `runningAs`). */
  machineType?: MachineTypeStatus | null;
  /** Resolved Machine capability state (`configured`, `effectiveNextStart`, `runningAs`). */
  machineCapability?: MachineCapabilityStatus | null;
  /** Whether the managed UnClassic Linux Runtime is installed and valid on this host. */
  unclassicRuntimeAvailable?: boolean | null;
  /** Whether the UnClassic volume currently holds ATA device 1 during this run. */
  unclassicDiskAttached?: boolean;
  /** Whether the unified SheepStation Disc is attached via the transient `.Disk` companion. */
  transientDiscAttached?: boolean;
  /** Full UnClassic runtime status/install/remove view for direct control inside UnClassic settings. */
  unclassicView?: UnclassicView | null;
  /** Backend-computed RAM / Virtual Memory / System Architecture eligibility DTOs (`get_vm_policies`). */
  vmPolicies?: VmPoliciesDto | null;
}

/** The stored SheepSSL choice (#3757). No key is Automatic; the backend writes only `on`/`off`.
 * A leftover pre-#3757 exact `false` reads as Automatic, as the backend's migration
 * (`migrate_branch_era_sheepssl`) will store it; every other value reads as the engine resolves
 * it (`engineChoice`). */
export type SheepSslChoice = "auto" | "on" | "off";
export function sheepSslChoice(saved: string | null | undefined): SheepSslChoice {
  if (saved === "false") return "auto";
  return engineChoice(saved);
}

/** The simplifier's stored choice (#47): exactly what the engine resolves, with no migration. */
export function sheepSslSimplifyChoice(saved: string | null | undefined): SheepSslChoice {
  return engineChoice(saved);
}

/** The engine's `parse_choice` (sheepssl_policy.cpp): case-insensitive `1/on/true/yes` is On,
 * `0/off/false/no` is Off; `auto`, unset and anything unrecognised (which the engine ignores) are
 * Automatic. A hand-edited prefs file therefore shows what the Mac will actually do. */
function engineChoice(saved: string | null | undefined): SheepSslChoice {
  const v = (saved ?? "").toLowerCase();
  if (v === "1" || v === "on" || v === "true" || v === "yes") return "on";
  if (v === "0" || v === "off" || v === "false" || v === "no") return "off";
  return "auto";
}

/** Whether the per-Mac PDF printer is enabled (Issue #13). Unset defaults to On. */
export function printerEnabled(saved: string | null | undefined): boolean {
  const norm = (saved ?? "").trim().toLowerCase();
  if (norm === "off" || norm === "false" || norm === "0" || norm === "no") return false;
  return true;
}

/**
 * "Insert SheepStation Disc" under the Optical Drive (#3757, #434). Enabled on running Coherent
 * NewWorld Macs via ATAPI-first (when slot 1 is free) or transient read-only `.Disk` fallback
 * (when slot 1 is occupied); otherwise disabled with the short reason. Each component then adds
 * its own line from the manifest: what to do inside the Mac, its help page, and a note when it
 * does not apply to this Mac (the certificate when SheepSSL is off). The help page is inside
 * the Mac (10.0.2.2 is the host as the guest sees it), so it is shown as an address to type
 * there, not as a link the host browser would open.
 */
export function renderGuestToolsGroup(
  vm: VmProfile,
  isRunning: boolean,
  status: GuestToolsStatus | null | undefined,
  transientDiscAttached = false,
  unclassicDiskAttached = false,
): string {
  const readiness = guestToolsReadiness(
    vm,
    isRunning,
    status,
    transientDiscAttached,
    unclassicDiskAttached,
  );
  const updateCue = guestToolsUpdateCue(status);
  const installSummary = guestToolsInstallSummary(status);
  const notes = guestToolsNotes(status).map((note) => `<p class="ss-text-muted" data-guest-tools-component>
      <strong>${escapeHtml(note.component)}:</strong> ${escapeHtml(note.text)}${note.guideUrl
        ? ` Or, inside the Mac, open <code>${escapeHtml(note.guideUrl)}</code> in its web browser.`
        : ""}</p>`).join("");
  return `<div class="form-group" id="guest-tools-group">
      <span class="form-label">SheepStation Disc</span>
      <div class="settings-actions" style="display: flex; gap: 8px; margin-top: 8px;">
        <button class="btn btn-secondary btn-sm" data-action="insert-guest-tools" data-id="${escapeAttr(vm.id)}" ${readiness.enabled ? "" : 'disabled aria-describedby="guest-tools-reason"'}>Insert SheepStation Disc</button>
        ${transientDiscAttached ? `<button class="btn btn-secondary btn-sm" data-action="detach-transient-sheepstation-disc" data-id="${escapeAttr(vm.id)}">Detach SheepStation Disc</button>` : ""}
      </div>
      ${installSummary ? `<p class="ss-text-muted" id="guest-tools-install-status" data-guest-tools-install-status="${escapeAttr(installSummary.kind)}"><strong>Guest status:</strong> ${escapeHtml(installSummary.text)}</p>` : ""}
      ${updateCue ? `<p class="ss-text-muted" id="guest-tools-update" data-guest-tools-update><strong>Update available:</strong> ${escapeHtml(updateCue)}</p>` : ""}
      ${readiness.reason ? `<p class="ss-text-muted" id="guest-tools-reason"><strong>${escapeHtml(readiness.reason)}</strong></p>` : ""}
      <p class="ss-text-muted">With the Mac running, choose Insert SheepStation Disc, open the disc on its desktop and double-click "SheepStation Setup" (or open a tool or app installer folder directly). If you can’t see it, type “sheep” in the disc window and press Command-O.</p>
      ${notes}
    </div>`;
}

/**
 * The per-Mac SheepSSL setting (#3725, #3757) for the Networking page: Automatic (default),
 * On or Off. Automatic follows SheepStation's default for the engine in use.
 *
 * The engine runs the bridge only when three things hold, and this control is enabled only
 * when all three are visible here: the engine was built with it, the Mac uses Internet (NAT)
 * (the bridge lives in slirp; `nonet` or another backend turns it off), and the Mac is shut
 * down (the parent fieldset). Otherwise the control is disabled with the reason, and the saved
 * choice is shown and kept, so switching back to Internet (NAT) restores it.
 * It is not limited by Ethernet adapter, ROM or OS: slirp sits under both adapters.
 */
function renderSheepSslSetting(sheepsslEngine: boolean | null | undefined, automaticOn: boolean): string {
  const choice = sheepSslChoice(getPref("sheepssl"));
  const natOn = getPref("ether") === "slirp" && !/^(?:true|yes|1)$/i.test(getPref("nonet") || "");
  const label = { auto: "Automatic", on: "On", off: "Off" }[choice];
  const reason = sheepsslEngine === false
    ? "Unavailable: the SheepShaver engine in use was built without SheepSSL."
    : sheepsslEngine !== true
      ? "Checking whether this SheepShaver engine includes SheepSSL…"
      : !natOn
        ? `Available only with Internet (NAT) networking.${choice !== "auto" ? ` The saved choice (${label}) is kept for when you switch back.` : ""}`
        : "";
  // What Automatic does right now, on this engine and network. Shown only once the engine is
  // known, so "currently on" is never claimed for an engine that has not been checked.
  const automaticNow = choice === "auto" && sheepsslEngine != null
    ? `Automatic: currently ${sheepsslEngine && natOn && automaticOn ? "on" : "off"}.`
    : "";
  return `<div class="form-group">
        <label for="setting-sheepssl">SheepSSL secure web (experimental)</label>
        <select class="input" id="setting-sheepssl" aria-describedby="sheepssl-help" ${reason ? "disabled" : ""}>
          <option value="auto" ${choice === "auto" ? "selected" : ""}>Automatic (default)</option>
          <option value="on" ${choice === "on" ? "selected" : ""}>On</option>
          <option value="off" ${choice === "off" ? "selected" : ""}>Off</option>
        </select>
        ${reason ? `<p class="ss-text-muted" id="sheepssl-reason"><strong>${escapeHtml(reason)}</strong></p>` : ""}
        <p class="ss-text-muted" id="sheepssl-help">${automaticNow ? `<strong id="sheepssl-automatic-now">${automaticNow}</strong> ` : ""}Lets classic browsers open secure (https://) web pages. macOS checks each site’s certificate. Each classic browser needs the SheepStation certificate installed once: start the Mac, choose Insert SheepStation Disc in its CD/DVD settings, and run "SheepStation Setup" (or inside the Mac open <code>http://10.0.2.2:4430/</code>). Covers secure web pages (port 443) only. Automatic follows SheepStation’s default. Takes effect the next time this Mac starts.</p>
      </div>`;
}

/**
 * "Simplify modern web pages" (#47), directly under the SheepSSL setting: Automatic (default),
 * On or Off, stored as the per-Mac `sheepssl_simplify` pref (no key = Automatic, like
 * `sheepssl`). The simplifier is part of the SheepSSL bridge, so it applies only while SheepSSL
 * would run. The control is enabled only when that is visible here: the engine reads the pref,
 * the Mac uses Internet (NAT), and SheepSSL resolves to on (an explicit On, or Automatic on an
 * engine whose Automatic is on). Otherwise it is disabled with the reason, and a saved choice is
 * shown and kept for when SheepSSL is back.
 */
export function renderSheepSslSimplifySetting(
  sheepsslEngine: boolean | null | undefined,
  sheepsslAutomaticOn: boolean,
  simplifyEngine: boolean | null | undefined,
  simplifyAutomaticOn: boolean,
): string {
  const choice = sheepSslSimplifyChoice(getPref("sheepssl_simplify"));
  const natOn = getPref("ether") === "slirp" && !/^(?:true|yes|1)$/i.test(getPref("nonet") || "");
  const sslChoice = sheepSslChoice(getPref("sheepssl"));
  const sslOn = sheepsslEngine === true && natOn && (sslChoice === "on" || (sslChoice === "auto" && sheepsslAutomaticOn));
  const label = { auto: "Automatic", on: "On", off: "Off" }[choice];
  const kept = choice !== "auto" ? ` The saved choice (${label}) is kept.` : "";
  const reason = sheepsslEngine === false
    ? "Unavailable: the SheepShaver engine in use was built without SheepSSL."
    : simplifyEngine === false
      ? "Unavailable: the SheepShaver engine in use cannot simplify web pages."
      : sheepsslEngine !== true || simplifyEngine !== true
        ? "Checking whether this SheepShaver engine can simplify web pages…"
        : !natOn
          ? `Available only with Internet (NAT) networking.${kept}`
          : !sslOn
            ? `Applies only while SheepSSL secure web is on.${kept}`
            : "";
  const automaticNow = choice === "auto" && simplifyEngine != null && sheepsslEngine != null
    ? `Automatic: currently ${simplifyEngine && sslOn && simplifyAutomaticOn ? "on" : "off"}.`
    : "";
  return `<div class="form-group">
        <label for="setting-sheepssl-simplify">Simplify modern web pages</label>
        <select class="input" id="setting-sheepssl-simplify" aria-describedby="sheepssl-simplify-help" ${reason ? "disabled" : ""}>
          <option value="auto" ${choice === "auto" ? "selected" : ""}>Automatic (default)</option>
          <option value="on" ${choice === "on" ? "selected" : ""}>On</option>
          <option value="off" ${choice === "off" ? "selected" : ""}>Off</option>
        </select>
        ${reason ? `<p class="ss-text-muted" id="sheepssl-simplify-reason"><strong>${escapeHtml(reason)}</strong></p>` : ""}
        <p class="ss-text-muted" id="sheepssl-simplify-help">${automaticNow ? `<strong id="sheepssl-simplify-automatic-now">${automaticNow}</strong> ` : ""}Rewrites secure (https://) pages into plain HTML that classic browsers can show: scripts are removed, newer layout tags and images are replaced with ones the browser knows, and characters the Mac cannot display are spelled out. Each simplified page starts with a “Simplified by SheepStation · View original” line; View original shows that page as the site sent it. Best effort: some pages still look wrong, and it is not a safety filter. Automatic follows SheepStation’s default (on). Takes effect the next time this Mac starts.</p>
      </div>`;
}

/**
 * Per-Mac SheepStation PDF printer settings (Issue #13) on the Networking page.
 * Uses slirp's in-process 10.0.2.2:515 LPD route, so it requires Internet (NAT)
 * and an engine carrying `NewSheep-Engine-Capability/printer/1`.
 */
function renderPrinterSetting(
  context: SettingsRenderContext,
): string {
  const on = printerEnabled(getPref("printer"));
  const natOn = getPref("ether") === "slirp" && !/^(?:true|yes|1)$/i.test(getPref("nonet") || "");
  const savedDir = (getPref("printer_dir") || "").trim();
  const displayDir = savedDir || context.defaultPrinterDir || "~/Documents/SheepStation Prints";
  const printerEngine = context.printerEngine;

  const reason = printerEngine === false
    ? "Unavailable: the SheepShaver engine in use was built without the PDF printer."
    : printerEngine !== true
      ? "Checking whether this SheepShaver engine includes the PDF printer…"
      : !natOn
        ? "Available only with Internet (NAT) networking. Switch Networking to Internet (NAT) to print from Mac OS 9."
        : "";

  const subDisabled = Boolean(reason) || !on;

  return `<div class="form-group" id="printer-settings-group">
        <label for="setting-printer">SheepStation PDF printer</label>
        <select class="input" id="setting-printer" aria-describedby="printer-help" ${reason ? "disabled" : ""}>
          <option value="on" ${on ? "selected" : ""}>On (default)</option>
          <option value="off" ${!on ? "selected" : ""}>Off</option>
        </select>
        ${reason ? `<p class="ss-text-muted" id="printer-reason"><strong>${escapeHtml(reason)}</strong></p>` : ""}
        <p class="ss-text-muted" id="printer-help">Receives Mac OS 9 LaserWriter 8 LPR print jobs on <code>10.0.2.2:515</code> without binding a host port. Start this Mac, choose Insert SheepStation Disc in its CD/DVD settings, and run "Setup Printer" to install the SheepStation PDF desktop printer.</p>
      </div>
      <div class="form-group">
        <label for="setting-printer_dir">Save prints to</label>
        <div style="display: flex; gap: 8px; align-items: center;">
          <input type="text" class="input" id="setting-printer_dir" value="${escapeAttr(displayDir)}" readonly style="flex: 1;" ${subDisabled ? "disabled" : ""} />
          <button type="button" class="btn btn-secondary btn-sm" data-action="pick-setting-printer-dir" ${subDisabled ? "disabled" : ""}>Choose Folder…</button>
          ${savedDir ? `<button type="button" class="btn btn-secondary btn-sm" data-action="reset-setting-printer-dir" ${subDisabled ? "disabled" : ""}>Use Default</button>` : ""}
        </div>
      </div>`;
}

/**
 * Live-mutable "Open in Preview after printing" setting (Issue #35 Phase 2).
 * Rendered OUTSIDE the running-Mac `<fieldset disabled>` lock because updating
 * the host watcher's `open_preview` flag takes effect on the very next print
 * without shutting down Mac OS 9 — keeping strict parity with the in-guest toggle.
 */
function renderPrinterOpenPreviewSetting(
  vm: VmProfile,
  context: SettingsRenderContext,
): string {
  const on = printerEnabled(getPref("printer"));
  const natOn = getPref("ether") === "slirp" && !/^(?:true|yes|1)$/i.test(getPref("nonet") || "");
  const openPreview = vm.printer_open_preview === true;
  const subDisabled = context.printerEngine !== true || !natOn || !on;
  return `<div class="form-group">
        <label for="setting-printer_open_preview">Open in Preview after printing</label>
        <select class="input" id="setting-printer_open_preview" ${subDisabled ? "disabled" : ""}>
          <option value="false" ${!openPreview ? "selected" : ""}>Off (save quietly)</option>
          <option value="true" ${openPreview ? "selected" : ""}>On (open finished PDFs in Preview)</option>
        </select>
      </div>`;
}

/**
 * Host-wide PDF converter status and on-demand Install/Remove actions (Issue #34).
 * Rendered OUTSIDE the running-Mac `<fieldset disabled>` lock because the engine
 * resolves `gs` per print job, so installing or removing the converter takes effect
 * on the very next print without shutting down Mac OS 9.
 */
function renderPdfConverterSection(context: SettingsRenderContext): string {
  const on = printerEnabled(getPref("printer"));
  const ghostscriptAvailable = context.ghostscriptAvailable;
  const ghostscriptSource = context.ghostscriptSource ?? (ghostscriptAvailable === true ? "system" : ghostscriptAvailable === false ? "none" : null);
  const managedInstalled = context.ghostscriptManagedInstalled === true || ghostscriptSource === "managed";
  if (!on && !managedInstalled) return "";

  const installerAvailable = context.ghostscriptInstallerAvailable === true;
  const version = (context.ghostscriptVersion || "").trim();
  const sizeMb = context.ghostscriptInstallerBytes && context.ghostscriptInstallerBytes > 0
    ? Math.max(1, Math.round(context.ghostscriptInstallerBytes / (1024 * 1024)))
    : 12;
  const busy = context.pdfConverterBusy ?? null;

  const gsStatus = ghostscriptSource === "managed"
    ? `PDF (SheepStation PDF converter${version ? ` ${version}` : ""} installed)`
    : ghostscriptAvailable === true
      ? "PDF (Ghostscript found on this Mac)"
      : ghostscriptAvailable === false
        ? installerAvailable
          ? `PostScript only — install the optional PDF converter (~${sizeMb} MB, Ghostscript${version ? ` ${version}` : ""}, AGPL-3.0) to save PDFs.`
          : "PostScript only — install Ghostscript for PDF (for example: brew install ghostscript)."
        : "Checking Ghostscript availability…";

  const converterAction = ghostscriptAvailable === false && installerAvailable
    ? `<div style="display: flex; gap: 8px; align-items: center; margin-top: 6px;">
        <button type="button" class="btn btn-secondary btn-sm" id="btn-install-pdf-converter" data-action="install-pdf-converter" ${busy ? "disabled" : ""}>${busy === "install" ? "Installing PDF Converter…" : "Install PDF Converter"}</button>
        <span class="ss-text-muted">Downloaded on demand and verified with SHA-256. Takes effect on the next print job.</span>
      </div>`
    : managedInstalled
      ? `<div style="display: flex; gap: 8px; align-items: center; margin-top: 6px;">
          <button type="button" class="btn btn-secondary btn-sm" id="btn-remove-pdf-converter" data-action="remove-pdf-converter" ${busy ? "disabled" : ""}>${busy === "remove" ? "Removing…" : "Remove PDF Converter"}</button>
        </div>`
      : "";

  return `<div class="form-group" id="printer-converter-group" style="margin-top: 16px; align-items: start;">
        <div class="settings-field-heading"><label>PDF converter</label></div>
        <div>
          <p class="ss-text-muted" id="printer-gs-status" style="margin-top: 0;">${escapeHtml(gsStatus)}</p>
          ${converterAction}
        </div>
      </div>`;
}

export interface VdeHostStatus {
  helperFound: boolean;
  socketFound: boolean | null;
}

export function vdeHostStatusText(status: VdeHostStatus, custom: boolean): string {
  const socket = status.socketFound === null
    ? "SheepStation checks this endpoint at startup."
    : status.socketFound
      ? "Socket file found. SheepStation checks the connection at startup."
      : custom
        ? "No socket file found at the configured path."
        : "No socket file found at the usual default path.";
  if (status.socketFound === true) return socket;
  const helper = status.helperFound
    ? "The vde_switch command was found on this Mac."
    : "The vde_switch command was not found. To run your own switch, one option is brew install vde.";
  return `${socket} ${helper}`;
}

/**
 * #1897: say which Virtual Memory state the running emulator reported. The diagnostic
 * `forced-zero` state (once the default) must not read as "off": Mac OS treats it as VM that failed to start, shows two
 * memory alerts and disables extensions (File Exchange, CD drivers). Only the receipt is
 * shown; nothing here is inferred from the launch settings.
 *
 * #2531: this and renderGuestVmPublicationStatus() are receipt-level evidence (issue numbers,
 * "launch pair", "shadow publication") and render ONLY in Diagnostics, which is behind expert
 * mode. Overview states the per-Mac setting in plain words and the Console footer uses
 * shared/console-resources.ts. Do not render these on an everyday surface; sections.test.ts
 * checks that Overview stays free of them even while a receipt is present.
 */
export function renderGuestVmStateNotice(vmState: string | null | undefined): string {
  if (vmState === "forced-zero") {
    return `<p class="ss-text-muted"><strong>Warning: Virtual Memory is forced off for this run, not switched off.</strong> Mac OS sees this as Virtual Memory that failed to start: it shows two memory alerts at startup and runs with extensions disabled, so features such as File Exchange and CD drivers may be missing. This is a diagnostic opt-in, not a SheepStation setting.</p>`;
  }
  if (vmState === "hybrid") {
    return `<p class="ss-text-muted"><strong>Virtual Memory stays off for this run.</strong> If the Mac's Memory control panel has Virtual Memory off, startup runs exactly as on real hardware. If it asks for Virtual Memory, SheepShaver declines and Mac OS starts the way it does with Virtual Memory switched off: no warnings, extensions load. This is the Off setting, or the default outside Virtual Memory's supported setup (64 MB, 1024 MB, New Classic or another ROM).</p>`;
  }
  if (vmState === "switched-off") {
    return `<p class="ss-text-muted"><strong>Virtual Memory is switched off for this run</strong>, the way the Memory control panel turns it off. Extensions load normally.</p>`;
  }
  if (vmState === "guest-controlled") {
    return `<p class="ss-text-muted"><strong>This Mac's own Virtual Memory setting decides</strong> for this run: if its Memory control panel asks for Virtual Memory, Mac OS starts it.</p>`;
  }
  return "";
}

/** Diagnostics' statement of what the next launch forwards for each stored choice (#3451). */
const GUEST_VM_NEXT_LAUNCH = {
  auto: "Follow Mac OS (default): no launch variable, so the emulator's default applies",
  on: "On: NS_M18_GUEST_VM_OFF=0, so Mac OS decides",
  off: "Off: NS_M18_GUEST_VM_OFF=1, so a Virtual Memory request is declined",
} as const;

function renderGuestVmPolicyNotice(vmPolicy: string | null | undefined): string {
  if (vmPolicy === "guest-controlled") {
    return `<p class="ss-text-muted"><strong>Startup policy: this Mac's own Virtual Memory setting decides</strong> for this run (awaiting Virtual Memory startup check). If its Memory control panel asks for Virtual Memory, Mac OS starts it.</p>`;
  }
  if (vmPolicy === "hybrid") {
    return `<p class="ss-text-muted"><strong>Startup policy: Virtual Memory stays off for this run</strong> (awaiting Virtual Memory startup check). If the Mac's Memory control panel asks for Virtual Memory, SheepShaver declines it.</p>`;
  }
  return "";
}

function renderGuestVmRuntimeStatus(status: GuestVmRuntimeStatus | null | undefined): string {
  const stateNotice = renderGuestVmStateNotice(status?.vmState);
  const preStartVmPolicyNotice = !status?.vmState ? renderGuestVmPolicyNotice(status?.vmPolicy) : "";
  return (stateNotice || preStartVmPolicyNotice) + renderGuestVmPublicationStatus(status);
}

/**
 * The publication half of the Diagnostics evidence. #3451: under Follow Mac OS no launch variable
 * is forwarded, yet the emulator's default can still be guest-controlled, so `requested` (an
 * explicit `NS_M18_GUEST_VM_OFF=0`) is no longer the only way Virtual Memory can start. The
 * run's `[VM-STATE]` receipt, when present, decides what this says; `requested` is only the
 * fallback before that receipt arrives.
 */
function renderGuestVmPublicationStatus(status: GuestVmRuntimeStatus | null | undefined): string {
  if (!status) return `<p class="ss-text-muted">Runtime status appears while SheepStation is supervising a running Mac.</p>`;
  if (status.observed) {
    return `<p class="ss-text-muted"><strong>Virtual Memory shadow publication observed.</strong> SheepStation emitted its Virtual Memory shadow publication receipt${status.observation ? `: <code>${escapeHtml(status.observation)}</code>` : ""}. This confirms Mac OS reached its Virtual Memory startup handoff; on its own it does not establish that Virtual Memory activation completed.</p>`;
  }
  if (
    status.vmState === "guest-controlled" ||
    (!status.vmState && (status.vmPolicy === "guest-controlled" || status.requested))
  ) {
    return `<p class="ss-text-muted"><strong>Not yet observed.</strong> Mac OS may start Virtual Memory for this run, but SheepStation has not emitted its Virtual Memory publication receipt. This is not evidence that Virtual Memory is off: Mac OS may still be starting, or its Memory control panel may have Virtual Memory off.</p>`;
  }
  if (!status.vmState && status.vmPolicy !== "hybrid") {
    return `<p class="ss-text-muted"><strong>No Virtual Memory receipt yet for this run.</strong></p>`;
  }
  return "";
}

/**
 * The Work Disk and any writable Library titles, beside the system disk.
 *
 * Every row states what the disk is, where it is, and what the host may currently do
 * with it. That last part is not decoration -- the host's access changes with where the
 * disk is, and a rule the user cannot see is a rule they will violate.
 *
 * These consume no ATA device and no CD tray, which is why this group has none of the
 * "device 1 is taken" conditions the Exchange Disk and Optical Drive groups below carry:
 * a Work Disk and an inserted disc coexisting is the measured point of the mechanism.
 */
export function renderWritableVolumesGroup(
  vm: VmProfile,
  isRunning: boolean,
  context: SettingsRenderContext,
): string {
  const status = context.writableVolumes;
  const supported = status ? status.supported : true;
  const volumes = status?.volumes ?? [];
  const view = { running: isRunning, measured: status?.measured ?? false };

  const rows = volumes
    .map((volume) => {
      const controls = volumeActionControls(volume, view);
      const id = escapeAttr(vm.id);
      const path = escapeAttr(volume.path);
      const button = (
        action: string,
        label: string,
        enabled: boolean,
        title = "",
      ) =>
        `<button class="btn btn-secondary btn-sm" data-action="${action}" data-id="${id}" data-volume="${path}" ${enabled ? "" : "disabled"}${title ? ` title="${escapeAttr(title)}"` : ""}>${escapeHtml(label)}</button>`;
      return `
        <div class="file-input writable-volume" data-volume-row="${path}">
          <span class="file-path"><strong>${escapeHtml(volume.label)}</strong><br>${escapeHtml(volumeRowSummary(volume, view))}</span>
        </div>
        <div class="settings-actions" style="display: flex; gap: 8px; margin: 4px 0 12px;">
          ${button("drop-files-on-volume", "Add Files…", controls.canDropFiles, "Copy files from this computer onto the disk. They appear on the Mac a moment later.")}
          ${volume.handedOver
            ? (volume.handoverDir ? button("show-volume-folder", "Show in Finder", true, "Open the folder that holds this disk's files.") : "")
              + button("put-volume-back", "Put Back on the Mac", controls.canPutBack, "Write the folder's contents back and give the disk to the Mac.")
            : button("hand-over-volume", "Open on This Computer…", controls.canHandOver, "Take the disk off the Mac and open its contents in a folder here. It is not on the Mac until you put it back.")}
          ${controls.canRetryPutBack ? button("retry-retained-put-back", "Retry Saved Changes", true, "Retry the preserved host changes in a fresh safe window.") : ""}
          ${controls.canDiscardRetained ? button("discard-retained-handover", "Discard Saved Changes…", true, "Permanently discard the preserved host changes before removing this disk or Mac.") : ""}
          ${controls.canAttach ? button("attach-writable-volume", "Connect", true) : ""}
          ${controls.canDetach ? button("detach-writable-volume", "Disconnect", true) : ""}
          ${button("forget-writable-volume", "Remove…", controls.canRemove, "Disconnect this disk from this Mac.")}
        </div>`;
    })
    .join("");

  const canCreate = supported && !(status?.hasWorkDisk ?? false);
  // An unsupported Mac shows its own reason below; starting it again would not help.
  const restartNote = status?.supported
    ? volumesNeedRestartNote({
        running: isRunning,
        armedAtLaunch: status.armedAtLaunch,
        volumes: status.volumes,
      })
    : null;
  return `
    <div class="form-group">
      <span class="form-label">Work Disk &amp; Software Disks</span>
      ${restartNote ? `<p class="configuration-lock-note">${escapeHtml(restartNote)}</p>` : ""}
      ${rows || '<p class="ss-text-muted">No writable disks yet.</p>'}
      <div class="settings-actions" style="display: flex; gap: 8px; margin-top: 8px;">
        <button class="btn btn-secondary btn-sm" data-action="create-work-disk" data-id="${escapeAttr(vm.id)}" ${canCreate ? "" : "disabled"}>Create Work Disk…</button>
        <button class="btn btn-secondary btn-sm" data-action="attach-writable-disk-image" data-id="${escapeAttr(vm.id)}" ${supported ? "" : "disabled"}>Attach Writable Disk Image…</button>
      </div>
      <p class="ss-text-muted">${supported
        ? "A Work Disk is a second hard drive for this Mac. It keeps what you put on it, and it works at the same time as an inserted disc. Titles from the Software Library get their own writable copy, so installers run and saves are kept."
        : escapeHtml(status?.reason || "This Mac cannot use writable disks.")}</p>
      ${supported
        ? '<p class="ss-text-muted">If the Mac is using a file on one of these disks when you ask for it, it will say so and nothing will happen -- close the file on the Mac and try again.</p>'
        : ""}
    </div>`;
}

export function normalizeMouseGrabScale(value: string): number {
  const parsed = Number.parseInt(value, 10);
  if (!Number.isFinite(parsed)) return 150;
  return Math.min(400, Math.max(25, parsed));
}

/** Accept only the offered ADB poll rates; anything else falls back to 0 = device rate.
 * 0 is the authentic ~91Hz cadence; the listed alternatives are all SLOWER and exist for
 * diagnosis only. Faster-than-device is deliberately not offered (it would overclock the
 * emulated ADB bus) and the emulator clamps it anyway. */
export function normalizeAdbPollHz(raw: string): number {
  const n = Number.parseInt(raw, 10);
  return n === 60 || n === 30 || n === 15 ? n : 0;
}

// Keep hardware identities honest: the imported-image option above uses the verified generic
// removable ATA path; it is not evidence that USB Mass Storage, a Zip device, or a floppy exists.
/**
 * Disk repair after an unclean shutdown: an end-user behaviour, not an expert knob.
 *
 * It was stranded in Advanced beside the JIT and the SDL renderer, which is where a user
 * looking for anything about disks would never think to look.
 */
export function renderAutoConfirmRepair(vm: VmProfile, isRunning: boolean): string {
  return `
      <div class="form-group">
        <label for="setting-auto_confirm_repair">Auto-Confirm Disk Repair ${isRunning ? '<span class="hot-reload-badge restart">Requires restart</span>' : ""}</label>
        <select class="input" id="setting-auto_confirm_repair" ${isRunning ? "disabled" : ""}>
          <option value="true" ${vm.auto_confirm_repair === false ? "" : "selected"}>On — confirm it for you (default)</option>
          <option value="false" ${vm.auto_confirm_repair === false ? "selected" : ""}>Off — show the alert</option>
        </select>
        <p class="ss-text-muted">After an unclean shutdown, Mac OS checks the disk and asks you to confirm. Leave this on to have it confirmed for you.</p>
      </div>`;
}

export function renderFutureRemovableHardware(): string {
  return `<div class="settings-editor-help-row planned-capabilities"><span>Other removable hardware <span class="planned-capabilities__badge">Planned</span></span>${settingsHelpButton("future-hardware")}</div>`;
}

export function renderSettingsSectionContent(
  vm: VmProfile,
  isRunning: boolean,
  section: string,
  context: SettingsRenderContext,
): string {
  const isNewWorld = vm.machine_target === "newworld";
  const isNewClassic = isNewWorld && vm.system_architecture === "newclassic";
  // The supported native launch bypasses the classic .Sony and serial drivers, and
  // its ROM supplies 'ppcf'. The OS target alone can't identify that launch path.
  const usesProductRom = isNewWorld && !isNewClassic && !vm.rom_override
    && vm.media_rom?.family === "v02.28";
  const hostCallAvailable = usesProductRom && vm.storage_topology === "native-separate-v1"
    && (!vm.os_target || vm.os_target === "macos922");
  const hostedOpenGlNeedsBootMediaRom = Boolean(vm.rom_override) && !vm.hosted_opengl;
  const hasPersistentDisk = hasPersistentNewWorldDisk(vm);
  const installPhase = newWorldInstallPhase(vm);
  const currentScreen = getPref("screen") || vm.screen;
  // Kept in step with the emulator's advertised catalogue (NSDisplayBuildModeList,
  // SheepShaver/src/machine/display_modes.cpp): all catalogue entries have distinct
  // Apple mode IDs so the guest can switch between them at runtime from Monitors.
  const screenPresets = [
    "win/640/480",
    "win/800/600",
    "win/1024/768",
    "win/1152/768",
    "win/1280/720",
    "win/1280/800",
    "win/1152/900",
    "win/1440/900",
    "win/1280/1024",
    "win/1680/1050",
    "win/1600/1200",
    "win/1920/1080",
    "win/1920/1200",
    "win/2560/1440",
    "win/2560/1600",
  ];
  const customScreen = !screenPresets.includes(currentScreen);
  const currentScreenW = currentScreen.split("/")[1] || "800";
  const currentScreenH = currentScreen.split("/")[2] || "600";
  const debugEnv = context.debugEnvVars(vm.id);
  const mouseGrabScale = normalizeMouseGrabScale(getPref("mousegrabscale") || "150");
  // How each absent key is read -- and why the three answers differ -- lives in pref-policy.ts,
  // which is unit-tested. Do not re-derive any of these here.
  const hardCursorOn = hardwareCursorOn(getPref("hardcursor"), isNewWorld);
  const followWindowOn = followWindowSizeOn(getPref("dynamic_resize"));
  const modeListPolicy = videoModeListPolicy(getPref("video_mode_list"));
  const graphicsAdapter = currentGraphicsAdapter(vm);
  const showSheepStationAdapter = offersSheepStationAdapter(
    graphicsAdapter,
    context.developerTools,
    vm.graphics_adapter,
  );
  const adapterConflict = isNewWorld ? graphicsAdapterRecordConflict(vm) : null;
  const adapterDisplay = graphicsAdapterDisplayPolicy(graphicsAdapter);

  const sections: Record<string, string> = {
    display: (() => {
      const presets = screenPresets;
      const isCustom = customScreen;
      const currentW = currentScreenW;
      const currentH = currentScreenH;
      const currentFrameskip = getPref("frameskip") || "1";
      // ATI owns its guest modes, so these Default Display controls stay in a
      // separate fold with their ids, stored values and lock predicates intact.
      // Switching adapters recovers those preferences; Ps host resizing instead
      // uses the native driver catalogue and does not consume these controls.
      const followControls = `
      <div class="form-group">
        <label for="setting-dynamic_resize">Follow Window Size </label>
        <select class="input" id="setting-dynamic_resize" ${isRunning || !adapterDisplay.followsHostWindow ? "disabled" : ""}>
          <option value="true" ${adapterDisplay.followsHostWindow && followWindowOn ? "selected" : ""}>On — change the Mac desktop resolution</option>
          <option value="false" ${!adapterDisplay.followsHostWindow || !followWindowOn ? "selected" : ""}>Off — scale the existing desktop</option>
        </select>
        <p class="ss-text-muted">${graphicsAdapter === "r100"
          ? "The experimental Radeon R100 display uses a fixed guest mode. Select SheepStation Display, ATI Rage 128 Pro, or Standard Display to follow window changes."
          : graphicsAdapter === "rage128"
          ? "When you drag the Mac window to a new size, SheepStation shows the nearest valid ATI size and asks before switching. Applying it can pause and redraw Mac OS for several seconds. Larger modes may use fewer colours."
          : "When you drag the Mac window to a new size, SheepStation asks before changing the Mac to the nearest offered resolution. Applying it can pause and redraw Mac OS for several seconds. Turn this off for a fixed desktop that scales to fit."}</p>
      </div>
`;
      const sizingControls = `
      <div class="form-group">
        <label for="setting-screen-preset">Startup Resolution </label>
        <select class="input" id="setting-screen-preset" ${isRunning || !adapterDisplay.managesStartupResolution ? "disabled" : ""}>
          ${presets
            .map((s) => `<option value="${s}" ${currentScreen === s ? "selected" : ""}>${s.replace("win/", "").replace("/", "×")}</option>`)
            .join("")}
          <option value="custom" ${isCustom ? "selected" : ""}>Custom...</option>
        </select>
        <p class="ss-text-muted">${graphicsAdapter === "rage128"
          ? "Rage 128 owns its display modes. Choose a verified guest mode such as 640x480, 800x600, or 1024x768 in Mac OS Monitors; this Default-driver startup setting does not configure it."
          : graphicsAdapter === "r100"
            ? "Radeon R100 / 7200-class currently boots at a fixed 640x480. This Default-driver startup setting is preserved but does not configure the ATI display."
            : "The size this Mac starts at. You can switch to another size at any time in Mac OS: Apple menu → Control Panels → Monitors. A size chosen there is remembered and used at the next start instead of this one."}</p>
      </div>
      <div class="form-group" id="custom-res-group" style="${isCustom && adapterDisplay.managesStartupResolution ? "" : "display:none"}">
        <span class="form-label">Custom Resolution</span>
        <div class="settings-actions" style="display: flex; gap: 8px; align-items: center; flex-wrap: wrap;">
          <input type="number" class="input" id="setting-screen-w" aria-label="Width in pixels" value="${escapeAttr(currentW)}"
                 min="320" max="4095" style="width: 100px;" ${isRunning || !adapterDisplay.managesStartupResolution ? "disabled" : ""} />
          <span>×</span>
          <input type="number" class="input" id="setting-screen-h" aria-label="Height in pixels" value="${escapeAttr(currentH)}"
                 min="240" max="3000" style="width: 100px;" ${isRunning || !adapterDisplay.managesStartupResolution ? "disabled" : ""} />
          <button type="button" class="btn btn-secondary btn-sm" id="btn-match-device-res" ${isRunning || !adapterDisplay.managesStartupResolution ? "disabled" : ""}>Match Device Display</button>
        </div>
        <p class="ss-text-muted">Custom startup sizes belong to ${graphicsAdapter === "sheepstation" ? "SheepStation Display" : "Standard Display"} (up to 4095×3000). Click Match Device Display to match the host screen's viewport.</p>
      </div>
      <div class="form-group">
        <label for="setting-video_mode_list">Available Resolutions </label>
        <select class="input" id="setting-video_mode_list" ${isRunning || !adapterDisplay.managesAvailableResolutions ? "disabled" : ""}>
          <option value="full" ${modeListPolicy === "full" ? "selected" : ""}>Full — all modes that fit this display</option>
          <option value="authentic" ${modeListPolicy === "authentic" ? "selected" : ""}>Authentic — 4:3 and classic CRT modes only</option>
          <option value="legacy" ${modeListPolicy === "legacy" ? "selected" : ""}>Legacy — only modes below startup size</option>
        </select>
        <p class="ss-text-muted">${graphicsAdapter === "rage128"
          ? "The ATI NDRV supplies its own Monitors list; this Default-driver mode-list setting does not add or remove Rage 128 modes."
          : graphicsAdapter === "r100"
            ? "Radeon R100 / 7200-class is currently fixed at 640x480, so no additional modes are offered."
            : "Controls what resolutions are advertised in Mac OS Monitors. Full includes common 16:9 and 16:10 widescreen modes; Authentic restricts to historical 4:3/CRT sizes."}</p>
      </div>
`;

      const screen = adapterDisplay.managesStartupResolution
        ? `${followControls}${sizingControls}`
        : `${followControls}<div class="settings-editor-instruction"><p>${graphicsAdapter === "r100"
            ? "The experimental Radeon display is fixed at <strong>640×480</strong>."
            : "Choose a screen size in Mac OS: <strong>Apple menu → Control Panels → Monitors</strong>."}</p>
            ${graphicsAdapter === "rage128" ? '<p class="ss-text-muted">640×480, 800×600 and 1024×768 are verified.</p>' : ""}</div>
          ${renderDisclosure({ className: "display-sizing-fold", summary: "Standard Display options", body: `<div class="expert-content"><p class="ss-text-muted">These controls apply only to Standard Display. Their stored values are preserved when ATI graphics is selected.</p>${sizingControls}</div>` })}`;
      const updates = `<div class="form-group">
        <label for="setting-frameskip">Refresh Rate</label>
        <select class="input" id="setting-frameskip">
          ${[
            { v: "0", label: "Maximum (60 fps, every tick)" },
            { v: "1", label: "Every frame (60 fps)" },
            { v: "2", label: "Every 2nd frame (30 fps)" },
            { v: "4", label: "Every 4th frame (15 fps)" },
            { v: "8", label: "Every 8th frame (8 fps)" },
            { v: "12", label: "Every 12th frame (5 fps)" },
          ].map((option) => `<option value="${option.v}" ${currentFrameskip === option.v ? "selected" : ""}>${option.label}</option>`).join("")}
        </select>
        <p class="ss-text-muted">Fewer display updates can reduce CPU use. Mac OS keeps running at full speed.</p>
      </div>`;
      const graphics = `${usesProductRom ? "" : `<div class="form-group">
        <label for="setting-gfxaccel">QuickDraw</label>
        <select class="input" id="setting-gfxaccel" ${isRunning ? "disabled" : ""}>
          <option value="true" ${getPref("gfxaccel") !== "false" ? "selected" : ""}>Enabled (recommended)</option>
          <option value="false" ${getPref("gfxaccel") === "false" ? "selected" : ""}>Disabled</option>
        </select>
      </div>`}
      ${isNewWorld ? `${adapterConflict ? `<div class="setup-callout error" role="alert">${escapeHtml(adapterConflict)}</div>` : ""}<div class="form-group">
        <label for="setting-graphics-adapter">Adapter</label>
        <select class="input" id="setting-graphics-adapter" ${isRunning || vm.hosted_opengl ? "disabled" : ""}>
          ${showSheepStationAdapter ? `<option value="sheepstation" ${graphicsAdapter === "sheepstation" ? "selected" : ""}>SheepStation Display (default)</option>` : ""}
          <optgroup label="Deprecated">
            <option value="default" ${graphicsAdapter === "default" ? "selected" : ""}>Standard Display (deprecated)</option>
            <option value="rage128" ${graphicsAdapter === "rage128" ? "selected" : ""}>ATI Rage 128 Pro (deprecated)</option>
            <option value="r100" ${graphicsAdapter === "r100" ? "selected" : ""}>Radeon R100 (experimental, deprecated)</option>
          </optgroup>
        </select>
        <p class="ss-text-muted">${graphicsAdapter === "rage128"
          ? "Deprecated compatibility option for software requiring ATI 3D. Uses the guest ATI driver's fixed modes; rendering remains incomplete."
          : graphicsAdapter === "r100"
            ? "Deprecated. Experimental 2D only, no 3D. Requires ATY,Rage6ag; fixed at 640x480. Repaints may be incomplete or the driver may wait."
            : graphicsAdapter === "sheepstation"
              ? "Default for new Mac OS 9.2.2 Macs. Accelerated 2D QuickDraw, desktop and widescreen resolutions, and Follow Window Size. Optional Hosted OpenGL Preview is available via Guest Tools."
              : "Deprecated compatibility option. Desktop and widescreen resolutions without 2D QuickDraw acceleration or hardware 3D."}</p>
      </div>` : ""}
      ${vm.hosted_opengl || (isNewWorld && !isNewClassic && installPhase === "installed" && (graphicsAdapter === "default" || graphicsAdapter === "sheepstation")) ? `<div class="form-group">
        <label for="setting-hosted-opengl">Hosted OpenGL Preview</label>
        <select class="input" id="setting-hosted-opengl" ${isRunning || hostedOpenGlNeedsBootMediaRom ? "disabled" : ""}${hostedOpenGlNeedsBootMediaRom ? ' aria-describedby="hosted-opengl-rom-requirement"' : ""}>
          <option value="false" ${!vm.hosted_opengl ? "selected" : ""}>Off</option>
          <option value="true" ${vm.hosted_opengl ? "selected" : ""}>On</option>
        </select>
        ${hostedOpenGlNeedsBootMediaRom
          ? `<p class="ss-text-muted" id="hosted-opengl-rom-requirement">Before installing Hosted OpenGL in this Mac, open ROM &amp; Compatibility and choose Use Boot Media ROM. Hosted OpenGL needs the ROM from this Mac's startup partition. If SheepStation cannot identify it, use a disk image with one bootable Mac OS 9.2.2 partition. If you already ran Install Hosted OpenGL, run Restore Apple OpenGL from Guest Tools or the Hosted OpenGL Setup disc.</p>`
          : `<p class="ss-text-muted">Use 32-bit color. Run Install Hosted OpenGL or Restore Apple OpenGL from Guest Tools (Hosted OpenGL folder) or the Hosted OpenGL Setup disc. Shut down this Mac and eject the disc before changing the setting. SheepStation checks the active SheepRazor 0.2.2 library (by Isaac Braud, GPL-2.0-or-later) and the Apple OpenGL backup before saving. Saved sessions are unavailable while the preview is on.</p>`}
      </div>` : ""}
      ${isNewWorld && graphicsAdapter === "rage128" ? `<div class="form-group">
        <div class="settings-field-heading"><label for="setting-host-3d-backend">Host 3D Renderer</label>${settingsHelpButton("host-3d")}</div>
        <select class="input" id="setting-host-3d-backend" ${isRunning ? "disabled" : ""}>
          <option value="auto" ${vm.host_3d_backend !== "cpu" ? "selected" : ""}>Automatic — Metal with CPU fallback</option>
          <option value="cpu" ${vm.host_3d_backend === "cpu" ? "selected" : ""}>CPU only — compatibility</option>
        </select>
        <p class="ss-text-muted">Automatic uses Metal when compatible, with the complete CPU renderer as fallback.</p>
      </div>` : ""}`;
      const scaling = `<div class="form-group">
        <label for="setting-scale_nearest">Filter</label>
        <select class="input" id="setting-scale_nearest" ${isRunning ? "disabled" : ""}>
          <option value="false" ${getPref("scale_nearest") !== "true" ? "selected" : ""}>Smooth (bilinear)</option>
          <option value="true" ${getPref("scale_nearest") === "true" ? "selected" : ""}>Sharp (nearest-neighbor)</option>
        </select>
      </div>
      <div class="form-group">
        <label for="setting-scale_integer">Integer Scaling</label>
        <select class="input" id="setting-scale_integer" ${isRunning ? "disabled" : ""}>
          <option value="false" ${getPref("scale_integer") !== "true" ? "selected" : ""}>Off — fit the window</option>
          <option value="true" ${getPref("scale_integer") === "true" ? "selected" : ""}>On — whole-pixel multiples</option>
        </select>
        <p class="ss-text-muted">Whole-pixel scaling may leave unused space around the Mac display.</p>
      </div>
      <div class="form-group">
        <label for="setting-seamless">Start in Seamless Mode</label>
        <select class="input" id="setting-seamless" ${isRunning || vm.disposable ? "disabled" : ""}>
          <option value="false" ${vm.disposable || (getPref("seamless") !== "true" && !vm.seamless) ? "selected" : ""}>Off — show full Mac desktop window</option>
          <option value="true" ${!vm.disposable && (getPref("seamless") === "true" || vm.seamless) ? "selected" : ""}>On — show Classic windows without a window frame</option>
        </select>
        <p class="ss-text-muted">${vm.disposable
          ? "Seamless mode is disabled on a disposable Spare Mac."
          : "Displays Classic Mac windows directly on your Mac desktop. You can also toggle Seamless Mode while this Mac is running."}</p>
      </div>`;
      return `<p class="settings-editor-purpose">Choose how this Mac displays and scales its desktop.</p>
        ${isRunning ? '<p class="configuration-lock-note" id="display-lock-note">Refresh rate applies live. Shut down this Mac to change the other display settings.</p>' : ""}
        ${settingsEditorGroup("Screen size", screen, "display-size")}
        ${settingsEditorGroup("Display updates", updates, "display-updates")}
        ${settingsEditorGroup("Graphics", graphics, "graphics-adapters")}
        ${settingsEditorGroup("Scaling", scaling, "scaling")}`;
    })(),
    storage: (() => {
      const disks = getPrefs("disk");
      const cdroms = getPrefs("cdrom");
      if (isNewWorld) {
        const media = vm.disk_paths[0] || "Not set";
        const check = context.mediaCheck?.vmId === vm.id ? context.mediaCheck : null;
        if (hasPersistentDisk) {
          const nativeStorage = vm.storage_topology === "native-separate-v1";
          const backups = context.backups.get(vm.id) || [];
          const retryCd = needsOs93RetryCd(vm);
          const checking = vm.os93_setup === "checking";
          const setupTitle = retryCd ? "OS 9.3 setup needs attention" : checking ? "Verify OS 9.3 installation" : "OS 9.3 setup in progress";
          const setupDetail = retryCd
            ? "With this Mac shut down, choose Retry with CD in the Library and select your universal Mac OS 9.2.2 CD."
            : checking
              ? "Shut down normally to verify the installed files. Start this Mac to continue if needed."
              : "Continue setup in the Library. To replace a moved or invalid CD, choose Change CD there. After a restore, check the installed version and resume with your universal 9.2.2 CD if needed.";
          const stateTitle = vm.os93_setup ? setupTitle : installPhase === "installed"
            ? (nativeStorage ? "Mac OS is installed on this Mac's disk." : "Installation target is selected.")
            : installPhase === "pending"
              ? (isRunning ? "Starting Mac OS…" : "Ready to start Mac OS.")
              : installPhase === "failed"
                ? "This Mac's disk did not start up."
              : "This Mac is using its installer.";
          const stateDetail = vm.os93_setup ? setupDetail : installPhase === "installed"
            ? (nativeStorage
              ? "It started up to the Finder on its own, without the installer disc."
              : "This writable disk belongs to this Mac and keeps changes between starts.")
            : installPhase === "pending"
              ? (isRunning ? "Mac OS is starting from this Mac's own disk." : "Start this Mac to use your installed system.")
              : installPhase === "failed"
                ? (vm.newworld_boot_detail || "Return to the installer to repair the system disk, or retry the target boot.")
              : "Finish installing Mac OS, choose Special → Shut Down inside Mac OS, then choose Finish Installation… below.";
          const systemPage = `
            <div class="setup-callout success" role="status">
              <strong>${escapeHtml(stateTitle)}</strong>
              <p>${escapeHtml(stateDetail)}</p>${usesOs93SetupCd(vm) && !checking ? OS93_STEPS : ""}
              ${!vm.os93_setup && installPhase !== "installed" && installPhase !== "pending" && installPhase !== "failed" && !isRunning
                ? `<button class="btn btn-primary btn-sm" data-action="mark-installed" data-id="${escapeAttr(vm.id)}">Finish Installation…</button>`
                : ""}
            </div>
            <div class="form-group">
              <span class="form-label">${nativeStorage ? "System Disk" : "This Mac's Disk"}</span>
              <div class="file-input">
                <span class="file-path">${escapeHtml(media)}</span>
                <span class="managed-badge">Writable</span>
              </div>
              <p class="ss-text-muted">This Mac's own disk, where Mac OS and your files live. It cannot be swapped for another disk; to use different install media, create another Mac.</p>
            </div>
            <div class="form-group">
              <span class="form-label">How This Mac Starts</span>
              <p class="ss-text-muted">${retryCd ? "This Mac starts from the hard disk until you retry setup." : checking ? OS93_EJECT_FALLBACK : vm.os93_setup ? OS93_DISC_GUIDANCE : nativeStorage
                ? (installPhase === "installer"
                  ? "Starts from the installer disc, with this Mac's own disk attached to install onto."
                  : "Starts from this Mac's own disk. The installer CD is ejected.")
                : (installPhase === "installed"
                  ? "Starts from the installed disk. Choosing Restart in Mac OS restarts inside the same running Mac."
                  : "Starts from the installer partition. A safety copy of the disk is created automatically before switching to the installed target; restoring it remains a role-aware support operation.")
              }</p>
            </div>
          `;
          const recoveryPage = `
            ${isRunning ? '<p class="configuration-lock-note">Shut down this Mac before backing up its disk.</p>' : ""}
            <div class="form-group">
              <span class="form-label">Recovery</span>
              <p class="ss-text-muted">SheepStation keeps the newest five backups inside this Mac. Restoring one puts the disk, and whether Mac OS is installed or still installing, back the way it was.</p>
              <button class="btn btn-secondary btn-sm" data-action="backup-disk" ${isRunning ? "disabled" : ""} title="Copies this Mac&#39;s disk into its own bundle. Nothing outside this Mac is touched.">Back Up Now…</button>
              ${backups.length === 0
                ? '<p class="ss-text-muted">No managed backups yet.</p>'
                : backups.map((backup) => `<div class="file-input" style="margin-top: 8px;">
                    <span class="file-path"><strong>${new Date(Number(backup.createdAt) * 1000).toLocaleString()}</strong><br>${escapeHtml(backup.reason.replaceAll("-", " "))} · ${escapeHtml(backup.newworldBootRole || "combined disk")} · ${formatGiB(backup.logicalBytes)} logical · ${formatGiB(backup.allocatedBytes)} allocated · ${escapeHtml(backup.copyMethod)}</span>
                    <button class="btn btn-secondary btn-sm" data-action="restore-backup" data-id="${escapeAttr(vm.id)}" data-backup-id="${escapeAttr(backup.id)}" ${isRunning ? "disabled" : ""}>Restore…</button>
                  </div>`).join("")}
            </div>
            ${nativeStorage && !vm.os93_setup ? `<div class="form-group">
              <span class="form-label">Installer Disc</span>
              <div class="file-input"><span class="file-path">${escapeHtml(vm.installer_media || "Not set")}</span><span class="managed-badge" title="Read-only. Used only to repair or reinstall Mac OS.">For repairs</span></div>
              ${isRunning || installPhase === "installer" || !vm.installer_media ? "" : `<button class="btn btn-secondary btn-sm" data-action="boot-installer-again" data-id="${escapeAttr(vm.id)}">Use Installer Next Time…</button>`}
              ${isRunning ? "" : `<button class="btn btn-secondary btn-sm" data-action="locate-native-installer" data-id="${escapeAttr(vm.id)}">${vm.installer_media ? "Choose Another Installer…" : "Choose Installer for Next Start…"}</button>`}
            </div>` : ""}
            ${renderAutoConfirmRepair(vm, isRunning)}`;
          const workPage = `
            ${installPhase === "installed" ? renderWritableVolumesGroup(vm, isRunning, context) : ""}
            ${nativeStorage && installPhase === "installed" ? `<div class="form-group">
              <span class="form-label">Removable Disk</span>
              <div class="file-input">
                <span class="file-path">${escapeHtml(vm.exchange_disk || "Not created")}</span>
                <span class="managed-badge">${vm.exchange_disk_kind === "imported-image" ? "Imported image · owned by this Mac" : "Use while this Mac is off"}</span>
              </div>
              <div class="settings-actions" style="display: flex; gap: 8px; margin-top: 8px;">
                <button class="btn btn-secondary btn-sm" data-action="create-exchange-disk" data-id="${escapeAttr(vm.id)}" ${isRunning || vm.exchange_disk || vm.runtime_optical_media || vm.exchange_disk_kind === "imported-image" ? "disabled" : ""}>${vm.exchange_disk_kind === "managed-exchange" && !vm.exchange_disk ? "Reconnect Removable Disk…" : "Create Removable Disk…"}</button>
                <button class="btn btn-secondary btn-sm" data-action="import-removable-disk" data-id="${escapeAttr(vm.id)}" ${isRunning || vm.exchange_disk || vm.runtime_optical_media || vm.exchange_disk_kind ? "disabled" : ""}>Import Disk Image…</button>
                ${vm.exchange_disk_kind === "imported-image" && !vm.exchange_disk ? `<button class="btn btn-secondary btn-sm" data-action="reconnect-removable-disk" data-id="${escapeAttr(vm.id)}" ${isRunning || vm.runtime_optical_media ? "disabled" : ""}>Reconnect Imported…</button>` : ""}
                <button class="btn btn-secondary btn-sm" data-action="import-exchange-file" data-id="${escapeAttr(vm.id)}" ${isRunning || !vm.exchange_disk || vm.exchange_disk_kind === "imported-image" ? "disabled" : ""}>Import File…</button>
                <button class="btn btn-secondary btn-sm" data-action="export-exchange-file" data-id="${escapeAttr(vm.id)}" ${isRunning || !vm.exchange_disk || vm.exchange_disk_kind === "imported-image" ? "disabled" : ""}>Export File…</button>
                <button class="btn btn-secondary btn-sm" data-action="disconnect-exchange-disk" data-id="${escapeAttr(vm.id)}" ${isRunning || !vm.exchange_disk ? "disabled" : ""}>Disconnect</button>
              </div>
              <p class="ss-text-muted">Create a removable disk to exchange files with macOS while this Mac is off. Or import an existing Mac disk image as a verified copy owned by this Mac. Mac OS sees either one as a removable disk it can eject. While one is attached, the CD drive cannot hold a disc.</p>
              ${/* #2531: the mechanism stays reachable for support, collapsed. */""}
              <div class="settings-editor-help-row"><span>Disk image compatibility</span>${settingsHelpButton("removable-disk")}</div>
            </div>` : ""}
          `;
          const unclassicHoldsSlot = Boolean(isRunning && context.unclassicDiskAttached);
          const opticalBlocked = usesOs93SetupCd(vm) || Boolean(vm.exchange_disk) || unclassicHoldsSlot;
          const opticalLabel = usesOs93SetupCd(vm) ? os93DiscLabel(vm) : vm.runtime_optical_media
            ? context.discLabelFor(vm.runtime_optical_media)
            : unclassicHoldsSlot
              ? "In use by UnClassic volume"
              : "No disc";
          const opticalPage = `
            ${nativeStorage && installPhase === "installed" ? `<div class="form-group">
              <span class="form-label">Optical Drive</span>
              <div class="file-input">
                <span class="file-path">${escapeHtml(opticalLabel)}</span>
                <span class="managed-badge">Read-only</span>
              </div>
              <div class="settings-actions" style="display: flex; gap: 8px; margin-top: 8px;">
                <button class="btn btn-secondary btn-sm" data-action="insert-runtime-optical" data-id="${escapeAttr(vm.id)}" ${opticalBlocked ? "disabled" : ""}>Insert Disc…</button>
                <button class="btn btn-secondary btn-sm" data-action="eject-runtime-optical" data-id="${escapeAttr(vm.id)}" ${!usesOs93SetupCd(vm) && vm.runtime_optical_media ? "" : "disabled"}>Eject Disc</button>
              </div>
              ${vm.exchange_disk
                ? `<p class="ss-text-muted">${escapeHtml(refusalText("opticalExchangeDiskHolds").consequence)}</p>
                   <p class="ss-text-muted configuration-mechanism">${escapeHtml(refusalText("opticalExchangeDiskHolds").mechanism)}</p>`
                : unclassicHoldsSlot
                  ? `<p class="ss-text-muted" role="status" data-unclassic-slot-notice>${escapeHtml(refusalText("opticalUnclassicDiskHolds").consequence)}</p>
                     <p class="ss-text-muted configuration-mechanism">${escapeHtml(refusalText("opticalUnclassicDiskHolds").mechanism)}</p>`
                  : '<p class="ss-text-muted">Disc images are mounted read-only. While the Mac is running, eject the disc inside Mac OS first, then choose Eject Disc here to forget it for the next start.</p>'}
            </div>
            ${renderGuestToolsGroup(vm, isRunning, context.guestTools, Boolean(context.transientDiscAttached), Boolean(isRunning && context.unclassicDiskAttached))}
            <div class="form-group" id="software-library-group">
              <span class="form-label">Software Library</span>
              <div class="settings-actions" style="display: flex; gap: 8px; margin-top: 8px;">
                <button class="btn btn-secondary btn-sm" data-action="show-catalog" data-id="${escapeAttr(vm.id)}" ${opticalBlocked ? "disabled" : ""}>Software Library…</button>
              </div>
              <p class="ss-text-muted">Browse classic Mac apps, Appearance themes, system add-ons, and games on your host Mac and insert them as a ready-to-use disc.</p>
            </div>` : ""}
          `;
          if (context.storageScope === "system") return `${systemPage}
            <button class="btn btn-secondary" data-action="switch-section" data-section="storage">Back Up or Repair System Disk…</button>`;
          if (context.storageScope === "work") return workPage;
          if (context.storageScope === "recovery") return `<p>Back up, restore, or repair this Mac’s system disk.</p>${recoveryPage}
            <button class="btn btn-secondary" data-action="switch-section" data-section="system-disk">View System Disk…</button>`;
          return `${systemPage}${recoveryPage}${workPage}${opticalPage}${renderFutureRemovableHardware()}`;
        }
        if (context.storageScope === "recovery") return `<p>This Mac has no managed system disk to back up or restore. Choose its startup image in Drive 1.</p>
          <button class="btn btn-secondary" data-action="switch-section" data-section="system-disk">Manage System Disk…</button>`;
        const mediaClass = check?.state === "error" ? "error" : check?.state === "valid" ? "success" : "";
        // #2531: two layers, as in shared/refusals.ts. The headline and first line say what the
        // user can do and what happens to their changes; the mechanism (accepted formats, the
        // per-start validation and source-preserving runtime copy) stays reachable in the collapsed
        // contextual help below. A backend check result (check.detail) is shown as-is.
        const mediaHeadline = check?.state === "checking"
          ? "Checking replacement media…"
          : media === "Not set"
            ? "Choose a Mac OS disc for this Mac to start from."
            : "This Mac starts from a read-only copy of this disc.";
        const mediaDetail = check?.detail || (media === "Not set"
          ? "Use a Mac OS 9.2.2 install CD image, or a Mac OS disk image."
          : "SheepStation never changes the original file.");
        return `
          ${isRunning ? '<p class="configuration-lock-note">Shut down this Mac to replace its boot media.</p>' : ""}
          <div class="setup-callout ${mediaClass}" id="settings-media-status" tabindex="-1" ${check?.state === "error" || media === "Not set" ? 'role="alert"' : 'role="status" aria-live="polite"'} ${check?.state === "checking" ? 'aria-busy="true"' : ""}>
            <strong>${mediaHeadline}</strong>
            ${check?.detail ? `<pre>${escapeHtml(mediaDetail)}</pre>` : `<p>${escapeHtml(mediaDetail)}</p>`}
          </div>
          <div class="form-group">
            <span class="form-label">Boot Media</span>
            <div class="file-input">
              <span class="file-path">${escapeHtml(media)}</span>
              <span class="managed-badge" title="SheepStation never writes to this file.">Read-only</span>
              <button class="btn btn-secondary btn-sm" data-action="pick-newworld-media" ${isRunning || check?.state === "checking" ? "disabled" : ""}>${check?.state === "checking" ? "Checking…" : "Replace"}</button>
            </div>
          </div>
          <div class="form-group">
            <span class="form-label">What Happens to Changes</span>
            <p class="ss-text-muted">Anything you change inside Mac OS is lost when this Mac shuts down. To keep your work, create a new Mac and install Mac OS onto its own disk.</p>
          </div>
          ${/* The mechanism stays in contextual help, away from a newcomer's first read. */""}
          <div class="settings-editor-help-row"><span>About startup media</span>${settingsHelpButton("startup-media")}</div>
          ${renderFutureRemovableHardware()}`;
      }
      return `
      ${isRunning ? '<p class="configuration-lock-note">Shut down this Mac to attach, remove, or resize disks and CDs.</p>' : ""}
      <div class="form-group">
        <span class="form-label">Disk Images</span>
        ${disks.length === 0
          ? '<p class="ss-text-muted">No disks attached.</p>'
          : disks.map((d, i) => `
            <div class="file-input" style="margin-bottom: 8px;">
              <span class="file-path">${escapeHtml(d)}</span>
              <button class="btn btn-secondary btn-sm" data-action="resize-disk" data-disk="${escapeAttr(d)}" title="${isRunning ? "Shut down this Mac to resize its disk" : "Change the size of this disk image"}" ${isRunning ? "disabled" : ""}>Resize…</button>
              <button class="btn btn-secondary btn-sm btn-danger-hover" data-action="remove-disk" data-index="${i}" title="${isRunning ? "Shut down this Mac to detach a disk" : "Detach this disk from this Mac. The image file is not deleted."}" ${isRunning ? "disabled" : ""}>Detach</button>
            </div>
          `).join("")
        }
        <div class="settings-actions" style="display: flex; gap: 8px; margin-top: 8px;">
          <button class="btn btn-secondary btn-sm" data-action="pick-setting-disk" ${isRunning ? "disabled" : ""}>+ Add Disk</button>
          <button class="btn btn-secondary btn-sm" data-action="backup-disk" ${isRunning ? "disabled" : ""} title="Copies this Mac&#39;s disks into its own bundle. Nothing outside this Mac is touched.">Backup Disks</button>
        </div>
      </div>
      <div class="form-group">
        <span class="form-label">CD-ROM</span>
        ${cdroms.length === 0
          ? `<div class="file-input">
              <span class="file-path">None</span>
              <button class="btn btn-secondary btn-sm" data-action="pick-setting-cd" ${isRunning ? "disabled" : ""}>Browse</button>
            </div>`
          : cdroms.map((c) => `
            <div class="file-input" style="margin-bottom: 8px;">
              <span class="file-path">${escapeHtml(c)}</span>
            </div>
          `).join("") + `
            <button class="btn btn-secondary btn-sm" data-action="pick-setting-cd" style="margin-top: 8px;" ${isRunning ? "disabled" : ""}>+ Add CD</button>`
        }
      </div>
      <div class="form-group">
        <label for="setting-nocdrom">CD-ROM Drive ${isRunning ? '<span class="hot-reload-badge restart">Shut down to change</span>' : ""}</label>
        <select class="input" id="setting-nocdrom" ${isRunning ? "disabled" : ""}>
          <option value="false" ${getPref("nocdrom") !== "true" ? "selected" : ""}>CD drive enabled</option>
          <option value="true" ${getPref("nocdrom") === "true" ? "selected" : ""}>CD drive disabled</option>
        </select>
      </div>
      ${renderAutoConfirmRepair(vm, isRunning)}
      ${renderFutureRemovableHardware()}
    `;
    })(),
    network: (() => {
      if (vm.disposable) {
        return `<div class="setup-callout" role="note" data-spare-network-notice>
          <strong>Disabled on a disposable Spare Mac.</strong>
          <p>Networking, SheepSSL, redirects, and the host PDF printer stay off on a disposable Spare Mac.</p>
        </div>`;
      }
      const ether = getPref("ether");
      const vde = ether === "vde" || ether?.startsWith("vde:");
      const endpoint = vde && ether?.startsWith("vde:") ? ether.slice(4) : "";
      const savedConnections = getPrefs("ether");
      const ambiguousVde = savedConnections.length > 1
        && savedConnections.some(value => value === "vde" || value.startsWith("vde:"));
      return `
      ${isNewWorld ? '<p class="ss-text-muted" id="network-922-note">This Mac has an Ethernet adapter. With Internet (NAT) it gets its address automatically (TCP/IP set to "Using DHCP Server"), and can reach the internet but cannot be reached from outside. AppleTalk starts on Ethernet at startup, though Internet (NAT) cannot carry AppleTalk between Macs.</p>' : ""}
      <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="network-lock-note"' : ""}>
      ${isRunning ? '<p class="configuration-lock-note" id="network-lock-note">Shut down this Mac to change its network configuration.</p>' : ""}
      ${hostCallAvailable || getPref("ethernet_adapter") === "host-call" ? `<div class="form-group">
        <label for="setting-ethernet-adapter">Ethernet adapter</label>
        <select class="input" id="setting-ethernet-adapter">
          <option value="gmac" ${getPref("ethernet_adapter") !== "host-call" ? "selected" : ""}>Apple GMAC (default)</option>
          <option value="host-call" ${hostCallAvailable ? "" : "disabled"} ${getPref("ethernet_adapter") === "host-call" ? "selected" : ""}>SheepStation host-call Ethernet (experimental)</option>
        </select>
        <p class="ss-text-muted">${hostCallAvailable ? "Host-call Ethernet uses a SheepStation guest driver." : "This configuration cannot use host-call Ethernet. Select Apple GMAC to restore the default."}</p>
      </div>` : ""}
      <div class="form-group">
        <label for="setting-ether">Networking</label>
        <select class="input" id="setting-ether"${vde || ambiguousVde ? ' aria-describedby="vde-setup"' : ""}>
          <option value="slirp" ${ether === "slirp" ? "selected" : ""}>Internet (NAT)</option>
          <option value="vde" ${vde ? "selected" : ""}>VDE Bridge (experimental)</option>
          <option value="" ${!ether ? "selected" : ""}>None</option>
        </select>
        ${ambiguousVde
          ? '<p id="vde-setup" class="ss-text-muted">This Mac has multiple saved networking entries. The Console reports any VDE connection failure at startup.</p>'
          : vde ? `<div id="vde-setup" class="ss-text-muted" style="text-wrap: pretty; overflow-wrap: anywhere;">
          <p>VDE Bridge needs a running switch. ${endpoint
            ? endpoint.includes("://") ? "The saved setting specifies a custom VDE endpoint." : `The saved endpoint is <code>${escapeHtml(endpoint)}</code>.`
            : `The saved setting uses the default endpoint, usually <code>/tmp/vde.ctl</code>.`}</p>
          <p id="vde-host-status" data-custom-endpoint="${Boolean(endpoint)}" role="status"></p>
          <p>Use an existing switch at that endpoint. ${endpoint
            ? "If you manage the switch, start it at the configured endpoint before starting this Mac."
            : "To run your own default switch, run <code>vde_switch -s /tmp/vde.ctl --nostdin</code> in Terminal and leave it running."}</p>
        </div>` : ether === "slirp" && !isNewWorld
          ? '<p class="ss-text-muted">For outbound internet, set guest TCP/IP to “Using DHCP Server”.</p>'
          : ""}
      </div>
      ${renderSheepSslSetting(context.sheepsslEngine, context.sheepsslAutomaticOn === true)}
      ${renderSheepSslSimplifySetting(context.sheepsslEngine, context.sheepsslAutomaticOn === true,
        context.sheepsslSimplifyEngine, context.sheepsslSimplifyAutomaticOn === true)}
      ${isNewWorld ? `<div class="form-group">
        <label for="setting-fastappletalk">AppleTalk startup</label>
        <select class="input" id="setting-fastappletalk">
          <option value="true" ${getPref("fastappletalk") === "true" ? "selected" : ""}>Fast (Internet/NAT)</option>
          <option value="false" ${getPref("fastappletalk") !== "true" ? "selected" : ""}>Compatible (AppleTalk/VDE)</option>
        </select>
        <p class="ss-text-muted">Fast keeps Open Transport and TCP/IP enabled, but shortens the AppleTalk router-discovery cadence. It reduced that measured startup phase by about 2.7 seconds. Choose Compatible for any network where you use AppleTalk; selecting VDE does this automatically because Fast may miss a slow router.</p>
      </div>` : ""}
      ${renderPrinterSetting(context)}
      </fieldset>
      ${renderPrinterOpenPreviewSetting(vm, context)}
      ${renderPdfConverterSection(context)}
    `;
    })(),
    input: `
      <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="input-lock-note"' : ""}>
      ${isRunning ? '<p class="configuration-lock-note" id="input-lock-note">Shut down this Mac to change its startup input behavior.</p>' : ""}
      ${isNewWorld && !isNewClassic ? `
      <div class="form-group">
        <label for="setting-mousebus">Mouse Connection</label>
        <select class="input" id="setting-mousebus" aria-describedby="mousebus-help">
          <option value="auto" ${getPref("mousebus") !== "adb" && getPref("mousebus") !== "usb" ? "selected" : ""}>Standard (automatic)</option>
          <option value="usb" ${getPref("mousebus") === "usb" ? "selected" : ""}>USB only</option>
          <option value="adb" ${getPref("mousebus") === "adb" ? "selected" : ""}>ADB only</option>
        </select>
        <p class="ss-text-muted" id="mousebus-help">Standard uses USB when Mac OS is ready and falls back to ADB if needed.</p>
      </div>
      ${getPref("mousebus") !== "adb" ? `
      <div class="form-group">
        <label for="setting-usbmouse16bit">USB Mouse Movement</label>
        <select class="input" id="setting-usbmouse16bit" aria-describedby="usbmouse16bit-help">
          <option value="true" ${getPref("usbmouse16bit") !== "false" ? "selected" : ""}>16-bit (standard)</option>
          <option value="false" ${getPref("usbmouse16bit") === "false" ? "selected" : ""}>8-bit (compatibility)</option>
        </select>
        <p class="ss-text-muted" id="usbmouse16bit-help">16-bit lets Mac OS receive fast movements in one report. Try 8-bit if the pointer behaves unexpectedly. To resume a saved state, use the same setting as when you saved it.</p>
      </div>` : ""}` : `
      <div class="form-group">
        <strong>Mouse Connection</strong>
        <p class="ss-text-muted">Standard (ADB). This Mac uses the Apple Desktop Bus for mouse input.</p>
      </div>`}
      <div class="form-group">
        <label for="setting-mousewheelmode">Mouse Wheel Mode</label>
        <select class="input" id="setting-mousewheelmode">
          <option value="0" ${getPref("mousewheelmode") !== "1" ? "selected" : ""}>Page Up/Down</option>
          <option value="1" ${getPref("mousewheelmode") === "1" ? "selected" : ""}>Cursor Up/Down</option>
        </select>
      </div>
      <div class="form-group">
        <label for="setting-mousewheellines">Mouse Wheel Lines</label>
        <input type="number" class="input" id="setting-mousewheellines" value="${escapeAttr(getPref("mousewheellines") || "3")}" min="1" max="20" />
      </div>
      <div class="form-group">
        <label for="setting-mousegrabscale">Captured Mouse Speed</label>
        <div class="mouse-sensitivity-control">
          <input type="range" class="mouse-sensitivity-slider" id="setting-mousegrabscale"
            min="25" max="400" step="25" value="${mouseGrabScale}"
            aria-valuetext="${mouseGrabScale}%" aria-describedby="mousegrabscale-help mousegrabscale-value" />
          <output class="mouse-sensitivity-value" id="mousegrabscale-value"
            for="setting-mousegrabscale">${mouseGrabScale}%</output>
        </div>
        <p class="ss-text-muted" id="mousegrabscale-help">A <strong>flat multiplier</strong>: it speeds up slow and fast movement by the same amount, so aiming stays predictable. 100% is neutral — one Mac pixel per unit your mouse moves — and the 150% default is a mild boost. <strong>For pointer speed, prefer Mac OS's own control:</strong> inside the guest, Control Panels → Mouse → Mouse Tracking. That is the setting Mac OS itself applies, and on a full Mac OS 9 install its default already feels right. Very high values here can make the pointer look like it steps rather than glides, because Mac OS moves it a fixed number of times per second and each step simply covers more ground. Takes effect on the next start.</p>
      </div>
      <div class="form-group">
        <label for="setting-mousegrabramp">Captured Mouse Acceleration</label>
        <select class="input" id="setting-mousegrabramp" aria-describedby="mousegrabramp-help">
          <option value="false" ${getPref("mousegrabramp") !== "true" ? "selected" : ""}>Off — same gain however fast you move</option>
          <option value="true" ${getPref("mousegrabramp") === "true" ? "selected" : ""}>On — use your Mac's own pointer acceleration</option>
        </select>
        <p class="ss-text-muted" id="mousegrabramp-help">A <strong>ramp</strong> rather than a multiplier: with it on, moving faster covers proportionally more distance, the way the pointer behaves everywhere else on your Mac. It applies on top of the speed setting above rather than replacing it — so the slider still sets the overall gain, and this decides whether that gain is constant or rises with speed. Off by default: in our own testing it made no noticeable difference, so if you can't feel it change anything, that is expected and the speed slider is the control you want.</p>
      </div>
      <div class="form-group">
        <label for="setting-init_grab">Auto-Grab Mouse on Start</label>
        <select class="input" id="setting-init_grab">
          <option value="false" ${getPref("init_grab") !== "true" ? "selected" : ""}>No — click inside the window to capture</option>
          <option value="true" ${getPref("init_grab") === "true" ? "selected" : ""}>Yes — grab cursor immediately on launch</option>
        </select>
        <p class="ss-text-muted">When off, the mouse stays free until your first click inside the guest window. That activation click is not sent to Mac OS. Focus loss releases automatically; ${escapeHtml(releaseChord(getPref("hotkey")))} releases while the window remains focused.</p>
      </div>
      <div class="form-group">
        <label for="setting-swap_opt_cmd">Swap Option/Command Keys</label>
        <select class="input" id="setting-swap_opt_cmd">
          <option value="false" ${getPref("swap_opt_cmd") !== "true" ? "selected" : ""}>No (Option=Option, Command=Command)</option>
          <option value="true" ${getPref("swap_opt_cmd") === "true" ? "selected" : ""}>Yes (swap Option ↔ Command)</option>
        </select>
      </div>
      <div class="form-group">
        <label for="setting-hotkey">Hotkey Modifier</label>
        <select class="input" id="setting-hotkey">
          <option value="1" ${(getPref("hotkey") || "1") === "1" ? "selected" : ""}>Ctrl</option>
          <option value="2" ${getPref("hotkey") === "2" ? "selected" : ""}>Opt</option>
          <option value="4" ${getPref("hotkey") === "4" ? "selected" : ""}>Cmd</option>
          <option value="3" ${getPref("hotkey") === "3" ? "selected" : ""}>Ctrl+Opt</option>
          <option value="5" ${getPref("hotkey") === "5" ? "selected" : ""}>Ctrl+Cmd</option>
          <option value="6" ${getPref("hotkey") === "6" ? "selected" : ""}>Opt+Cmd</option>
        </select>
        <p class="ss-text-muted">The modifier key(s) used with F5 (release mouse), Return (fullscreen), and Esc (force quit). Opt+Cmd is a good Mac-native choice.</p>
      </div>
      ${/* "Use Raw Keycodes" (setting-keycodes) is intentionally hidden on SDL3 macOS:
           SDL3 reports USB HID scancodes while shared/SDL/keycodes holds legacy
           X11/Quartz/SDL2 Cocoa codes and is unbundled, so enabling it triggers a
           missing-file warning or scrambles keys. Backend prefs ("keycodes" /
           "keycodefile") remain preserved for existing config compatibility.
           Original fix verified against SDL3 SDL_scancode.h / SDL_keycode.h and
           kanjitalk755/macemu 78c5a920df (absent upstream too). */""}
      </fieldset>
    `,
    sound: (() => {
      const micEnabled = getPref("soundin") === "true" || Boolean(vm.microphone_enabled);
      const micDevice = getPref("soundindevice") || vm.microphone_device || "";
      const camEnabled = getPref("camera") === "true" || Boolean(vm.camera_enabled);
      const camDevice = getPref("cameradevice") || vm.camera_device || "";
      const media = context.hostMediaDevices ?? null;
      const micPerm = media?.mic_permission ?? "unknown";
      const camPerm = media?.camera_permission ?? "unknown";
      const formatPerm = (p: string): string =>
        p === "authorized" ? "Allowed in System Settings"
          : p === "denied" ? "Denied in System Settings"
          : p === "restricted" ? "Restricted"
          : p === "not_determined" ? "Permission not requested yet"
          : p === "unsupported" ? "Unavailable on this host"
          : "Checking permission…";
      const micOptions = (media?.microphones ?? []).map((d) =>
        `<option value="${escapeAttr(d.name)}" ${micDevice === d.name ? "selected" : ""}>${escapeHtml(d.name)}${d.is_default ? " (Default)" : ""}</option>`
      );
      if (micDevice && !(media?.microphones ?? []).some((d) => d.name === micDevice)) {
        micOptions.push(`<option value="${escapeAttr(micDevice)}" selected>${escapeHtml(micDevice)} (Disconnected)</option>`);
      }
      const camOptions = (media?.cameras ?? []).map((d) =>
        `<option value="${escapeAttr(d.name)}" ${camDevice === d.name ? "selected" : ""}>${escapeHtml(d.name)}${d.is_default ? " (Default)" : ""}</option>`
      );
      if (
        camDevice &&
        camDevice !== "__test_pattern__" &&
        !(media?.cameras ?? []).some((d) => d.name === camDevice)
      ) {
        camOptions.push(`<option value="${escapeAttr(camDevice)}" selected>${escapeHtml(camDevice)} (Disconnected)</option>`);
      }
      return `
      <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="sound-lock-note"' : ""}>
      ${isRunning ? '<p class="configuration-lock-note" id="sound-lock-note">Shut down this Mac to change its sound configuration.</p>' : ""}
      <div class="form-group">
        <label for="setting-nosound">Sound</label>
        <select class="input" id="setting-nosound">
          <option value="false" ${getPref("nosound") !== "true" ? "selected" : ""}>Enabled</option>
          <option value="true" ${getPref("nosound") === "true" ? "selected" : ""}>Disabled</option>
        </select>
        <p class="ss-text-muted">Classic Mac OS system sounds, and audio from anything you run.
           Takes effect on the next start.</p>
      </div>
      <div class="form-group">
        <label for="setting-soundin">Microphone Input</label>
        <select class="input" id="setting-soundin" ${vm.disposable ? "disabled" : ""}>
          <option value="false" ${!micEnabled ? "selected" : ""}>Disabled</option>
          <option value="true" ${micEnabled ? "selected" : ""}>Enabled (.AppleSoundInput)</option>
        </select>
        <p class="ss-text-muted">${vm.disposable
          ? "Disabled on a disposable Spare Mac."
          : `Exposes your host microphone to Classic Mac OS Sound Input Manager and apps like SimpleSound. Permission: <strong>${escapeHtml(formatPerm(micPerm))}</strong>.
          ${micPerm !== "authorized" && micPerm !== "unsupported" ? `<button type="button" class="btn btn-secondary btn-sm" data-action="request-mic-permission" data-id="${escapeAttr(vm.id)}">Allow Microphone Access…</button>` : ""}`}</p>
      </div>
      <div class="form-group">
        <label for="setting-soundindevice">Microphone Device</label>
        <select class="input" id="setting-soundindevice" ${vm.disposable ? "disabled" : ""}>
          <option value="" ${!micDevice ? "selected" : ""}>System Default Microphone</option>
          ${micOptions.join("")}
        </select>
      </div>
      <div class="form-group">
        <label for="setting-camera_enabled">Camera Input</label>
        <select class="input" id="setting-camera_enabled" ${vm.disposable ? "disabled" : ""}>
          <option value="false" ${!camEnabled ? "selected" : ""}>Disabled</option>
          <option value="true" ${camEnabled ? "selected" : ""}>Enabled (QuickTime Camera)</option>
        </select>
        <p class="ss-text-muted">${vm.disposable
          ? "Disabled on a disposable Spare Mac."
          : `Exposes a host camera or Test Pattern to Classic Mac OS QuickTime camera apps after installing Setup Webcam from the Guest Tools disc. Permission: <strong>${escapeHtml(formatPerm(camPerm))}</strong>.
          ${camPerm !== "authorized" && camPerm !== "unsupported" ? `<button type="button" class="btn btn-secondary btn-sm" data-action="request-camera-permission" data-id="${escapeAttr(vm.id)}">Allow Camera Access…</button>` : ""}`}</p>
      </div>
      <div class="form-group">
        <label for="setting-camera_device">Camera Device</label>
        <select class="input" id="setting-camera_device" ${vm.disposable ? "disabled" : ""}>
          <option value="" ${!camDevice ? "selected" : ""}>System Default Camera</option>
          <option value="__test_pattern__" ${camDevice === "__test_pattern__" ? "selected" : ""}>Test Pattern (Color Bars)</option>
          ${camOptions.join("")}
        </select>
      </div>
      <div class="form-group">
        <span class="form-label">Startup Chime</span>
        <div class="file-input startup-sound-input">
          <span class="file-path" title="${escapeAttr(vm.startup_sound_name || "No startup chime")}">${escapeHtml(vm.startup_sound_name || "No Startup Chime")}</span>
          <button class="btn btn-secondary btn-sm" data-action="use-default-startup-sound" data-id="${escapeAttr(vm.id)}">Use SheepStation Chime</button>
          <button class="btn btn-secondary btn-sm" data-action="clear-startup-sound" data-id="${escapeAttr(vm.id)}">No Startup Chime</button>
          <button class="btn btn-secondary btn-sm" data-action="choose-startup-sound" data-id="${escapeAttr(vm.id)}">Choose File…</button>
        </div>
        <p class="ss-text-muted"><strong>Host-timed, not hardware-emulated.</strong> New Macs start with SheepStation's original bundled chime; existing Macs keep their prior choice. You can restore it, choose silence, or copy your own WAV/AIFF recording into this Mac's bundle. No Apple recording is included. The chime also stays silent when Sound is disabled.</p>
        <p class="ss-text-muted">Explore an <button class="btn-link" data-action="browse-startup-chimes">independent sound archive</button>, <button class="btn-link" data-action="watch-startup-chime-history">hear how Mac startup sounds changed over time</button>, or <button class="btn-link" data-action="read-startup-chime-history">read the original sound designer's account</button>. Only use recordings you have the right to use; SheepStation neither supplies nor licenses archive files.</p>
      </div>
      </fieldset>
    `;
    })(),
    advanced: `
      <p class="settings-editor-purpose">Startup and compatibility controls for this Mac.</p>
      ${isRunning ? '<p class="configuration-lock-note" id="advanced-lock-note">Shut down this Mac to change its emulator configuration.</p>' : ""}
      ${context.developerTools ? settingsEditorGroup("Runtime tuning", `
        <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""}>
          <div class="form-group"><label for="setting-jitcache">JIT Cache Size</label>
            <select class="input" id="setting-jitcache" ${isRunning ? "disabled" : ""}>
              ${["64M", "128M", "256M", "512M"].map((value) => `<option value="${value}" ${getPref("jitcachesize") === value ? "selected" : ""}>${value.replace("M", " MB")}</option>`).join("")}
            </select>
          </div>
        </fieldset>`, "advanced-runtime") : ""}
      ${settingsEditorGroup("Startup", isNewWorld ? usesProductRom
        ? `<p class="ss-text-muted">This Mac starts from its configured startup media. The Mac OS 9.2.2 ROM uses native startup instead of the legacy Boot Driver setting.</p>`
        : `<div class="form-group"><span class="form-label">Boot Driver</span>
          <div class="settings-editor-value"><strong>CD-ROM bootstrap (-62)</strong><span class="managed-badge">Profile managed</span></div>
          <p class="ss-text-muted">Managed by this Mac’s launch profile.</p>
        </div>` : `
        <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""}>
          <div class="form-group"><label for="setting-bootdriver">Boot Driver</label>
            <select class="input" id="setting-bootdriver" ${isRunning ? "disabled" : ""}>
              <option value="0" ${getPref("bootdriver") !== "-62" ? "selected" : ""}>Hard Disk</option>
              <option value="-62" ${getPref("bootdriver") === "-62" ? "selected" : ""}>CD-ROM</option>
            </select>
          </div>
        </fieldset>`, "advanced-startup")}
      ${/* #2871: one choice of how Mac OS runs; manifest-owned, see settings/system-architecture.ts. */""}
      ${isNewWorld ? settingsEditorGroup("System architecture", renderSystemArchitectureGroup(vm, isRunning, context.vmPolicies?.architecture), "system-architecture") : ""}
      ${settingsEditorGroup("Processor", `
        ${renderCpuSpeedControls(getPref("cpuspeed"))}
        <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""}>
          ${renderCpuClockControls(getPref("cpuclock"), isRunning)}
        </fieldset>`, "advanced-cpu-clock")}
      ${isNewWorld && !isNewClassic ? settingsEditorGroup("Storage bus", `
        <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""}>
          ${renderDiskTransferModeControls(vm.disk_transfer_mode, isRunning)}
        </fieldset>`, "advanced-disk-transfer-mode") : ""}
      ${settingsEditorGroup("Related settings", `
        <div class="settings-editor-link-row"><div><strong>Shared Folders</strong><p class="ss-text-muted">Choose the folder this Mac can access.</p></div><button class="btn btn-secondary" data-action="switch-section" data-section="shared-folder">Shared Folders…</button></div>
        <div class="settings-editor-link-row"><div><strong>Expert mode</strong><p class="ss-text-muted">An app-wide setting that applies to every Mac.</p></div><button class="btn btn-secondary" data-action="open-app-settings">SheepStation Settings…</button></div>
      `, "advanced-expert")}
      ${context.developerTools ? `
      ${renderDisclosure({ summary: `Expert Settings`, body: `
        <fieldset class="configuration-lock-group" ${isRunning ? 'disabled aria-describedby="advanced-lock-note"' : ""}><div class="expert-content">
          ${/* The fault handler permits ignoresegv only on the paravirtual path. */""}
          ${!isNewWorld ? `<div class="form-group">
            <label for="setting-ignoresegv">Ignore Illegal Memory Accesses</label>
            <select class="input" id="setting-ignoresegv">
              <option value="true" ${getPref("ignoresegv") !== "false" ? "selected" : ""}>Yes (recommended)</option>
              <option value="false" ${getPref("ignoresegv") === "false" ? "selected" : ""}>No (crash on SEGV)</option>
            </select>
            <p class="ss-text-muted">Some Mac OS software accesses memory outside its allocated range. Ignoring these prevents crashes at the cost of possible subtle glitches.</p>
          </div>` : '<p class="ss-text-muted">This Mac treats unexpected illegal memory accesses as errors.</p>'}
          <div class="form-group">
            <label for="setting-ignoreillegal">Ignore Illegal Instructions</label>
            <select class="input" id="setting-ignoreillegal">
              <option value="true" ${getPref("ignoreillegal") !== "false" ? "selected" : ""}>Yes (recommended)</option>
              <option value="false" ${getPref("ignoreillegal") === "false" ? "selected" : ""}>No (crash on SIGILL)</option>
            </select>
            <p class="ss-text-muted">Some ROM code contains instructions not supported by the emulator. Ignoring them keeps the system running.</p>
          </div>
          ${isNewWorld ? `
          <div class="form-group">
            <label for="setting-adbpollhz">ADB Input Poll Rate </label>
            <select class="input" id="setting-adbpollhz" ${isRunning ? "disabled" : ""}>
              <option value="0" ${getPref("adbpollhz") !== "30" && getPref("adbpollhz") !== "15" && getPref("adbpollhz") !== "60" ? "selected" : ""}>Authentic — device rate, ~91 Hz (recommended)</option>
              <option value="60" ${getPref("adbpollhz") === "60" ? "selected" : ""}>60 Hz (slower)</option>
              <option value="30" ${getPref("adbpollhz") === "30" ? "selected" : ""}>30 Hz (much slower)</option>
              <option value="15" ${getPref("adbpollhz") === "15" ? "selected" : ""}>15 Hz (diagnostic only)</option>
            </select>
            <p class="ss-text-muted">Used only by the legacy ADB input path. The default matches the real Cuda controller's ~11 ms cadence. <strong>Leave this alone unless you are diagnosing something</strong> — every other option only makes ADB input laggier, and none reduce CPU use.</p>
          </div>` : ""}
          <div class="form-group">
            <label for="setting-idlewait">Idle Wait</label>
            <select class="input" id="setting-idlewait">
              <option value="true" ${getPref("idlewait") !== "false" ? "selected" : ""}>Yes (save CPU when idle)</option>
              <option value="false" ${getPref("idlewait") === "false" ? "selected" : ""}>No</option>
            </select>
            <p class="ss-text-muted">Sleeps the host CPU when the guest is idle, reducing power and heat. Disable if the guest freezes during idle periods.</p>
          </div>

          ${usesProductRom ? `<p class="ss-text-muted">The Mac OS 9.2.2 ROM advertises AltiVec directly.</p>` : `<div class="form-group">
            <label for="setting-altivec">AltiVec Gestalt Shim</label>
            <select class="input" id="setting-altivec" ${isRunning ? "disabled" : ""}>
              <option value="false" ${getPref("altivec") === "false" ? "selected" : ""}>Disabled</option>
              <option value="true" ${getPref("altivec") !== "false" ? "selected" : ""}>Enabled (default)</option>
            </select>
            <p class="ss-text-muted">Advertises AltiVec to Mac OS when the ROM has no <code>'ppcf'</code> Gestalt selector. The PowerPC JIT translates AltiVec instructions regardless of this setting.${isNewClassic ? " New Classic saves and restores AltiVec vector registers across context switches, though complex apps remain experimental." : ""}</p>
          </div>`}
          <div class="form-group">
            <label for="setting-hardcursor">Hardware Cursor</label>
            <select class="input" id="setting-hardcursor">
              <option value="true" ${hardCursorOn ? "selected" : ""}>Hardware cursor</option>
              <option value="false" ${hardCursorOn ? "" : "selected"}>Software cursor</option>
            </select>
            <p class="ss-text-muted">The hardware cursor uses your own pointer, so there is nothing to capture or release and no second arrow to chase. The software cursor draws the classic Mac arrow inside the guest instead; choose it if the pointer misbehaves.</p>
          </div>
          ${usesProductRom ? `<p class="ss-text-muted">Host serial port mapping is unavailable with the Mac OS 9.2.2 ROM on this Mac.</p>` : `<div class="form-group">
            <label for="setting-seriala">Serial Port A</label>
            <input type="text" class="input" id="setting-seriala" value="${escapeAttr(getPref("seriala"))}" placeholder="e.g. /dev/tty.usbserial" />
            <p class="ss-text-muted">Maps to the guest's modem port. Use a host serial device path or leave empty.</p>
          </div>
          <div class="form-group">
            <label for="setting-serialb">Serial Port B</label>
            <input type="text" class="input" id="setting-serialb" value="${escapeAttr(getPref("serialb"))}" placeholder="e.g. /dev/tty.usbserial" />
            <p class="ss-text-muted">Maps to the guest's printer port.</p>
          </div>`}
          <div class="form-group">
            <label for="setting-keyboardtype">Keyboard Type</label>
            <input type="number" class="input" id="setting-keyboardtype" value="${escapeAttr(getPref("keyboardtype") || "5")}" />
            <p class="ss-text-muted">Keyboard type reported through the ADB compatibility driver. 5 = Apple Extended Keyboard II (default).${isNewWorld ? " The native Cuda keyboard uses a fixed type." : ""}</p>
          </div>

        </div></fieldset>
      ` })}` : ""}
    `,
    debug: `
      <p class="ss-text-muted" style="margin-bottom: 16px;">Set environment variables for the next launch. These control JIT diagnostics, verification, and tracing. Changes take effect on the next Start — they don't modify the prefs file.</p>
      ${isNewWorld ? `<div class="form-group">
        <span class="form-label">Guest Virtual Memory</span>
        ${/* #2503: the switch moved to Overview; Diagnostics keeps the run evidence. */""}
        <p class="ss-text-muted">Next launch: <strong>${GUEST_VM_NEXT_LAUNCH[guestVmChoice(vm)]}</strong>. Change it in Mac Memory → Virtual Memory.</p>
        <p class="ss-text-muted">No choice here turns Virtual Memory on inside Mac OS or changes its disk: Mac OS starts Virtual Memory only when its own Memory control panel asks for it.</p>
        ${renderGuestVmRuntimeStatus(context.guestVmRuntimeStatus)}
      </div>` : ""}
      <div class="form-group">
        <label for="debug-NS_JIT_VERIFY">JIT Verify Mode</label>
        <select class="input" id="debug-NS_JIT_VERIFY">
          <option value="" ${!debugEnv.NS_JIT_VERIFY ? "selected" : ""}>Off</option>
          <option value="1" ${debugEnv.NS_JIT_VERIFY === "1" ? "selected" : ""}>On — differential interp-vs-JIT check (VERY SLOW)</option>
        </select>
        <p class="ss-text-muted">Runs every block in both interpreter and JIT, compares results. Catches codegen bugs. Expect ~100x slowdown.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_JIT_NO_CHAIN">Disable Block Chaining</label>
        <select class="input" id="debug-NS_JIT_NO_CHAIN">
          <option value="" ${!debugEnv.NS_JIT_NO_CHAIN ? "selected" : ""}>Off (chaining enabled)</option>
          <option value="1" ${debugEnv.NS_JIT_NO_CHAIN === "1" ? "selected" : ""}>On — disable block chaining</option>
        </select>
        <p class="ss-text-muted">Forces every block to return to the dispatcher. Useful for isolating chaining-related bugs.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_JIT_NO_ROM">Disable ROM JIT</label>
        <select class="input" id="debug-NS_JIT_NO_ROM">
          <option value="" ${!debugEnv.NS_JIT_NO_ROM ? "selected" : ""}>Off (ROM JIT enabled)</option>
          <option value="1" ${debugEnv.NS_JIT_NO_ROM === "1" ? "selected" : ""}>On — interpret ROM code only</option>
        </select>
        <p class="ss-text-muted">Interpret ROM regions instead of JIT-compiling them. Isolates ROM vs RAM codegen bugs.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_USE_JIT">Force Interpreter</label>
        <select class="input" id="debug-NS_USE_JIT">
          <option value="" ${debugEnv.NS_USE_JIT !== "0" ? "selected" : ""}>JIT enabled (default)</option>
          <option value="0" ${debugEnv.NS_USE_JIT === "0" ? "selected" : ""}>Force interpreter (NS_USE_JIT=0)</option>
        </select>
        <p class="ss-text-muted">Completely disables the JIT. The emulator runs in pure interpreter mode.</p>
        <p class="ss-text-muted"><strong>Warning:</strong> Under the Follow Mac OS Virtual Memory default (or Virtual Memory On), <code>NS_USE_JIT=0</code> aborts with <code>[GUEST-IJIT] FATAL</code> once Virtual Memory routes to the instruction JIT. Set <strong>Mac Memory → Virtual Memory</strong> to <strong>Off</strong> before starting with Force Interpreter.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_JIT_PROFILE">Execution Profiler</label>
        <select class="input" id="debug-NS_JIT_PROFILE">
          <option value="" ${debugEnv.NS_JIT_PROFILE === "1" ? "" : "selected"}>Off</option>
          <option value="1" ${debugEnv.NS_JIT_PROFILE === "1" ? "selected" : ""}>On — count per-block executions (NS_JIT_PROFILE=1)</option>
        </select>
        <p class="ss-text-muted">Counts per-block JIT dispatches for Inspector's Hot Blocks, Block Timing, and Analysis tabs. Syncs with Inspector's Debug tab; takes effect on the next Start.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_JIT_TRACE_RING">Trace Ring</label>
        <select class="input" id="debug-NS_JIT_TRACE_RING">
          <option value="" ${!debugEnv.NS_JIT_TRACE_RING ? "selected" : ""}>Off</option>
          <option value="1" ${debugEnv.NS_JIT_TRACE_RING === "1" ? "selected" : ""}>On — circular trace buffer</option>
        </select>
        <p class="ss-text-muted">Records recent PCs in a ring buffer. Dumped on crash or stall. Helps diagnose infinite loops.</p>
      </div>
      <div class="form-group">
        <span class="form-label">Diagnostic Log Path</span>
        ${isNewWorld
          ? `<div class="managed-review"><strong>Per-run slot diagnostic log</strong><span class="managed-badge">Profile managed</span></div>
             <p class="ss-text-muted">New World stores this run's JIT diagnostics beside the authoritative slot boot log.</p>`
          : `<input type="text" class="input" id="debug-NS_JIT_DIAG_LOG" value="${escapeAttr(debugEnv.NS_JIT_DIAG_LOG || "")}" placeholder="/tmp/jit_diag.log" />
             <p class="ss-text-muted">Write JIT heartbeat diagnostics to this file instead of stderr.</p>`}
      </div>
      <div class="form-group">
        <label for="debug-NS_JIT_WATCH_ADDR">Watch Address (decimal, comma-separated)</label>
        <input type="text" class="input" id="debug-NS_JIT_WATCH_ADDR" value="${escapeAttr(debugEnv.NS_JIT_WATCH_ADDR || "")}" placeholder="e.g. 273866508" />
        <p class="ss-text-muted">Break when these guest addresses are written. For tracking down memory corruption.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_JIT_SKIP_OPC">Skip Opcode (decimal primary opcode)</label>
        <input type="text" class="input" id="debug-NS_JIT_SKIP_OPC" value="${escapeAttr(debugEnv.NS_JIT_SKIP_OPC || "")}" placeholder="e.g. 31" />
        <p class="ss-text-muted">Force a specific primary opcode to fall back to the interpreter. For isolating a broken handler.</p>
      </div>
      <div class="form-group">
        <label for="debug-NS_INPUT_LOCKOUT">Input Lockout</label>
        <select class="input" id="debug-NS_INPUT_LOCKOUT" data-action="runtime-toggle" data-rkey="input_lockout">
          <option value="" ${!debugEnv.NS_INPUT_LOCKOUT ? "selected" : ""}>Off — host mouse/keyboard active</option>
          <option value="1" ${debugEnv.NS_INPUT_LOCKOUT === "1" ? "selected" : ""}>On — ignore host input, automation (RPC) only</option>
        </select>
        <p class="ss-text-muted">Disables all host mouse and keyboard input to the emulator. Automation (RPC)-injected events still work. <strong>Live-toggleable</strong> — changes apply immediately while this Mac is running, or on the next start.</p>
      </div>
      <div class="form-group" style="margin-top: 24px; padding-top: 16px; border-top: 1px solid var(--ss-border);">
        <span class="form-label">Run Logs</span>
        <button class="btn btn-secondary btn-sm" data-action="view-logs">View Logs</button>
        <p class="ss-text-muted">Last 10 run logs are kept in this Mac's logs/ directory.</p>
      </div>
    `,
  };

  return sections[section] || "";
}
