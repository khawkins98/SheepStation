/**
 * "Insert Guest Tools" (#3757): when it is offered, and what it says.
 *
 * Guest Tools is a general package of things installed into the guest; the SheepSSL certificate
 * is its first component. So the item is not SheepSSL-gated: it is enabled when the Mac is
 * running and its CD drive is empty. Each component says for itself whether it applies to this
 * Mac (the backend's `guest_tools_status`), and the note under the item repeats that.
 *
 * Why only while running: a disc in the drive at startup makes the ROM try to boot it
 * (docs/dev/SHEEPSSL-BRIDGE-SPIKE.md), so Guest Tools only ever goes in through the running
 * Mac's optical-insert path, the one the Software Library uses. Why only with an empty drive:
 * the item never ejects anything on its own. The backend (`guest_tools_insert_refusal` in
 * main.rs) re-checks both with the same sentences.
 */
import { REFUSALS } from "./refusals.ts";
import { opticalRefusalKey } from "./device-menus.ts";
import type { VmProfile } from "./ipc-types.ts";

/** Mirrors `guest_tools::ComponentStatus` (camelCase over IPC). */
export interface GuestToolsComponent {
  id: string;
  name: string;
  version: number;
  description: string;
  folder: string;
  /** What the user does inside the Mac (from the manifest). */
  instructions: string | null;
  /** Optional help page for this component, opened inside the Mac. */
  guideUrl: string | null;
  /** null: no check, or one this app cannot evaluate. */
  applies: boolean | null;
  note: string | null;
  wizardOrder?: number | null;
  wizardDefault?: boolean | null;
  wizardEntry?: string | null;
  wizardMode?: "run" | "interactive" | null;
}

/** Mirrors `guest_tools::GuestToolsStatus`. */
export interface GuestToolsStatus {
  available: boolean;
  unavailableReason: string | null;
  volumeName: string;
  discVersion: number;
  components: GuestToolsComponent[];
  updateAvailable: boolean;
  seenDiscVersion: number | null;
  updatedComponents: string[];
  holdingOlderDisc: boolean;
  installedDiscVersion?: number | null;
  certInstalled?: boolean;
  tzInstalled?: boolean;
  unclassicDiskAttached?: boolean;
}

export const GUEST_TOOLS_LABEL = "Insert SheepStation Disc";
export const GUEST_TOOLS_UPDATE_LABEL = "Insert SheepStation Disc (Update Available)";
export const GUEST_TOOLS_NOT_RUNNING = "Start this Mac first. Guest Tools goes in while Mac OS is running.";
export const GUEST_TOOLS_TRAY_FULL = "Eject the current disc first.";
export const GUEST_TOOLS_UNCLASSIC_SLOT_BUSY =
  "UnClassic is using the second disk slot for this run. Shut down and turn off UnClassic in Mac Settings → UnClassic to insert SheepStation Disc.";
export const GUEST_TOOLS_CHECKING = "Checking for the SheepStation disc…";
export const SHEEPSTATION_DISC_ALREADY_ATTACHED = "SheepStation Disc is already attached. Eject or detach it first.";
export const TRANSIENT_SHEEPSTATION_DISC_SENTINEL = "__transient_sheepstation_disc__";

export interface GuestToolsReadiness {
  enabled: boolean;
  /** Short reason when disabled, else null. */
  reason: string | null;
}

function isSheepStationDiscOpticalPath(path: string | null | undefined): boolean {
  if (!path) return false;
  return /sheepstation-guest-tools-[^/\\]*\.img$/i.test(path);
}

/**
 * Whether "Insert SheepStation Disc" can be used now.
 * Coherent NewWorld dual-driver policy:
 * - Excludes New Classic, OldWorld, non-installed, and active `os93_setup`.
 * - Allows insertion even when ATAPI slot 1 is occupied by a non-SheepStation disc,
 *   removable disk, or UnClassic (backend falls back to transient read-only `.Disk`).
 * - Refuses double-attach when already attached in `.Disk` or ATAPI slot 1.
 */
export function guestToolsReadiness(
  vm: VmProfile,
  running: boolean,
  status: GuestToolsStatus | null | undefined,
  transientDiscAttached = false,
  _unclassicDiskAttached = false,
): GuestToolsReadiness {
  if (vm.system_architecture === "newclassic") {
    return {
      enabled: false,
      reason: "SheepStation Disc is only available on Coherent NewWorld Macs, not New Classic.",
    };
  }
  const refusal = opticalRefusalKey(vm);
  if (refusal === "opticalSetup" || refusal === "opticalOldWorld" || refusal === "opticalNotInstalled") {
    return { enabled: false, reason: REFUSALS[refusal].consequence };
  }
  if (transientDiscAttached || isSheepStationDiscOpticalPath(vm.runtime_optical_media)) {
    return { enabled: false, reason: SHEEPSTATION_DISC_ALREADY_ATTACHED };
  }
  if (status === undefined || status === null) return { enabled: false, reason: GUEST_TOOLS_CHECKING };
  if (!status.available) {
    return { enabled: false, reason: status.unavailableReason ?? "This build has no SheepStation disc." };
  }
  if (!running) return { enabled: false, reason: GUEST_TOOLS_NOT_RUNNING };
  return { enabled: true, reason: null };
}

/**
 * Whether to offer the first-run Guest Tools prompt for a running Mac this session.
 * Only prompts when the disc can actually be inserted right now, this Mac has never had Guest Tools
 * inserted, the user has not opted out for this Mac, and this session has not already prompted.
 */
export function shouldPromptGuestTools(
  vm: VmProfile,
  running: boolean,
  status: GuestToolsStatus | null | undefined,
  promptedThisSession: boolean,
): boolean {
  if (vm.os93_setup) return false;
  if (!running || promptedThisSession || vm.guest_tools_prompt_dismissed) return false;
  if (vm.runtime_optical_media || vm.exchange_disk || status?.unclassicDiskAttached) return false;
  if (!status || status.seenDiscVersion != null) return false;
  if (status.installedDiscVersion != null || status.certInstalled || status.tzInstalled) {
    return false;
  }
  return guestToolsReadiness(vm, running, status).enabled;
}

/** Offer insertion at native installer ejection only for Macs without prior Guest Tools use. */
function freshInstaller(vm: VmProfile, status?: GuestToolsStatus | null): boolean {
  return !vm.os93_setup && vm.machine_target === "newworld" && vm.storage_topology === "native-separate-v1"
    && vm.newworld_boot_role === "installer" && !vm.system_disk_import
    && !vm.runtime_optical_media && !vm.exchange_disk && !vm.guest_tools_prompt_dismissed
    && !vm.guest_tools_seen && !vm.guest_tools_installed && status?.seenDiscVersion == null
    && status?.installedDiscVersion == null && !status?.certInstalled && !status?.tzInstalled;
}

export function offerGuestToolsAtFinish(vm: VmProfile, status?: GuestToolsStatus | null): boolean {
  return !!status?.available && freshInstaller(vm, status);
}

export function offerUpdatesAtFinish(vm: VmProfile, status?: GuestToolsStatus | null): boolean {
  return (!vm.os_target || vm.os_target === "macos922") && freshInstaller(vm, status);
}

export type SetupDisc = "tools" | "updates" | "runtime";

export function setupDiscChoices(tools: boolean, updates: boolean, version: number): string {
  if (!tools && !updates) return "";
  return `<div role="radiogroup" aria-label="When Finder opens">
    <label class="guest-tools-prompt-remember"><input type="radio" name="setup-disc" value="skip" checked> Start without extras</label>
    ${tools ? `<label class="guest-tools-prompt-remember"><input type="radio" name="setup-disc" value="tools" id="tools-after-install"> ${version >= 9 ? "Insert SheepStation Disc and start setup" : "Insert SheepStation Disc"} when Finder opens</label>
    <p>Choose tools and apps to install from the unified SheepStation Disc. If needed, double-click <strong>SheepStation Setup</strong> on the disc.</p>` : ""}
    ${updates ? `<label class="guest-tools-prompt-remember"><input type="radio" name="setup-disc" value="runtime" id="runtime-after-install"> Choose runtime installers…</label>
    <p>For apps that ask for a newer CarbonLib or AppleScript. English Mac OS 9.2.2 only. You supply the installer disc file (.dsk) from a source you trust. Disconnect Shared Folders and back up first.</p>` : ""}
  </div>`;
}

/** Never persist an insertion request. A stale event cannot consume a newer launch. */
export class GuestToolsAfterInstall {
  private runs = new Map<string, { runId: number; disc: SetupDisc }>();
  private timers = new Map<string, ReturnType<typeof setTimeout>>();
  arm(id: string, runId: number, disc: SetupDisc = "tools") {
    this.clear(id);
    if (Number.isSafeInteger(runId) && runId > 0) this.runs.set(id, { runId, disc });
  }
  clear(id: string) {
    clearTimeout(this.timers.get(id));
    this.timers.delete(id);
    this.runs.delete(id);
  }

  /** Finder may restore windows after reporting the menu bar. Wait for that,
   * then let a short host dialog or storage action finish. Never retry an
   * actual insert or issue a delayed request after a long host sleep. */
  confirmed(id: string, runId: number | undefined, busy: () => boolean,
            ready: (run: number, disc: SetupDisc) => void, expired: (disc: SetupDisc) => void) {
    const request = this.runs.get(id);
    if (!runId || request?.runId !== runId || this.timers.has(id)) return;
    const deadline = Date.now() + 30_000;
    const attempt = () => {
      if (this.runs.get(id) !== request) return;
      if (Date.now() >= deadline) {
        this.clear(id);
        expired(request.disc);
      } else if (busy()) {
        this.timers.set(id, setTimeout(attempt, 1000));
      } else {
        this.clear(id);
        ready(runId, request.disc);
      }
    };
    this.timers.set(id, setTimeout(attempt, 3000));
  }
  pending(id: string) { return this.runs.has(id); }
}

export interface GuestToolsNote {
  component: string;
  text: string;
  guideUrl: string | null;
  notApplicable: boolean;
}

/**
 * What to do once the disc is in, one entry per component, all from the manifest: adding a
 * component adds its own note with no change here.
 */
export function guestToolsNotes(status: GuestToolsStatus | null | undefined): GuestToolsNote[] {
  return (status?.components ?? []).map((component) => ({
    component: component.name,
    text: component.id === "hosted-opengl" && component.applies === false && component.note
      ? component.note
      : [component.instructions ?? component.description,
        component.applies === false ? component.note : null].filter(Boolean).join(" "),
    guideUrl: component.guideUrl,
    notApplicable: component.applies === false,
  }));
}

/**
 * Toast copy shown after inserting the Guest Tools disc: points users to the top-level
 * "SheepStation Setup" wizard on the disc (and notes standalone tool folders).
 */
export function guestToolsInsertedMessage(status?: GuestToolsStatus | null): string {
  const volumeName = status?.volumeName || "SheepStation";
  return `Inserted SheepStation Disc -- look for "${volumeName}" on the Mac's desktop and double-click "SheepStation Setup" (or open a tool or app installer folder directly).`;
}

/**
 * Human-readable update cue when `updateAvailable` is true, or null otherwise.
 * Mentions updated components (when any changed) and whether an older SheepStation Disc
 * is still sitting in the drive. When `updateAvailable` is false, `holdingOlderDisc` is
 * ignored so a non-update disc difference (e.g. a host-input rebuild or an unseen Mac;
 * Guest Tools v1 never shipped publicly) never leaks an actionable older-disc update cue.
 */
export function guestToolsUpdateCue(status: GuestToolsStatus | null | undefined): string | null {
  if (!status || !status.available || !status.updateAvailable) return null;
  const byId = new Map(status.components.map((c) => [c.id, c.name]));
  const updatedNames = status.updatedComponents.map((id) => byId.get(id) ?? id);
  const versionDetail = status.seenDiscVersion != null
    ? `disc v${status.discVersion}, last inserted v${status.seenDiscVersion}`
    : `disc v${status.discVersion}`;
  const base = updatedNames.length > 0
    ? `Newer SheepStation Disc available (${versionDetail}; updated: ${updatedNames.join(", ")}).`
    : `Newer SheepStation Disc available (${versionDetail}).`;
  const showHoldingOlderDisc = status.updateAvailable && status.holdingOlderDisc;
  return showHoldingOlderDisc
    ? `${base} An older SheepStation Disc is in the drive — eject it, then choose Insert SheepStation Disc to update.`
    : base;
}

export interface GuestToolsInstallSummary {
  kind: "installed" | "disc-seen" | "unseen";
  text: string;
}

/**
 * Distinguish guest-reported Guest Tools installation (from the in-guest handshake) from
 * disc-seen-only (disc inserted into the drive without a setup completion report).
 * Design precedent: `utmapp/UTM` (`SPICE vdagent`), `insidegui/VirtualBuddy`
 * (`GuestAdditionsDiskImage.swift`), `mihaip/infinite-mac`.
 */
export function guestToolsInstallSummary(
  status: GuestToolsStatus | null | undefined,
): GuestToolsInstallSummary | null {
  if (!status || !status.available) return null;
  const installedDisc = status.installedDiscVersion ?? null;
  const certInstalled = Boolean(status.certInstalled);
  const tzInstalled = Boolean(status.tzInstalled);

  if (installedDisc != null || certInstalled || tzInstalled) {
    const versionPart = installedDisc != null ? ` (v${installedDisc})` : "";
    const certPart = certInstalled ? "CA cert: installed" : "CA cert: not reported";
    const tzPart = tzInstalled ? "Time zone: synced" : "Time zone: not reported";
    return {
      kind: "installed",
      text: `Reported installed in Mac OS${versionPart} — ${certPart}; ${tzPart}.`,
    };
  }

  if (status.seenDiscVersion != null) {
    return {
      kind: "disc-seen",
      text: `Disc v${status.seenDiscVersion} inserted only (in-guest setup not reported yet).`,
    };
  }

  return {
    kind: "unseen",
    text: "Not installed yet (disc not inserted).",
  };
}
