import { usesOs93SetupCd } from "../shared/os93-setup.ts";
import { renderGuestServices } from "./guest-services.ts";
import { MIN_UNCLASSIC_RAM_MB, renderRamOptions, renderRamHelp } from "./ram-choice.ts";
/** Focused editors for the item/value settings list, using the existing save actions. */
import { escapeAttr, escapeHtml } from "../shared/escape.ts";
import { fileName } from "../shared/format.ts";
import { currentGraphicsAdapter } from "../shared/graphics-start-choice.ts";
import { systemDiskPath } from "../shared/console-resources.ts";
import type { VmProfile } from "../shared/ipc-types.ts";
import { refusalText } from "../shared/refusals.ts";
import { hasPersistentNewWorldDisk, newWorldInstallPhase, startupInstallerPath } from "../shared/vm-state.ts";
import { NATIVE_NVRAM_SETTING_LABEL, nativeNvramHelp, nativeNvramSettingState } from "../shared/native-nvram-choice.ts";
import { guestVmChoice, renderGuestVmHelp, renderGuestVmOptions } from "./guest-vm-choice.ts";
import { currentSystemArchitecture } from "./system-architecture.ts";
import { renderMachineCapabilityControl } from "./machine-capability.ts";
import { renderMachineTypeControl } from "./machine-type.ts";
import { getPref, getPrefs } from "./prefs-cache.ts";
import { renderGuestToolsGroup, renderSettingsSectionContent, renderWritableVolumesGroup, type SettingsRenderContext } from "./sections.ts";
import { renderMacAutomationPage } from "./automation-page.ts";
import { renderUnclassic } from "./unclassic.ts";

function parseExtfsRootSpec(spec: string): { label: string; path: string; readOnly: boolean } | null {
  let rest = spec.trim();
  if (!rest) return null;
  let readOnly = false;
  if (rest.startsWith("ro:")) {
    readOnly = true;
    rest = rest.slice(3);
  }
  if (rest.startsWith("/")) {
    return { label: fileName(rest), path: rest, readOnly };
  }
  const eq = rest.indexOf("=");
  if (eq <= 0 || !rest.slice(eq + 1).startsWith("/")) return null;
  const path = rest.slice(eq + 1);
  return { label: rest.slice(0, eq) || fileName(path), path, readOnly };
}

export function renderHardwarePage(vm: VmProfile, running: boolean, page: string, context: SettingsRenderContext): string {
  return `<div class="settings-editor-content">${renderHardwarePageContent(vm, running, page, context)}</div>`;
}

function isUnclassicEligible(vm: VmProfile): boolean {
  return !vm.disposable
    && vm.machine_target === "newworld"
    && vm.storage_topology === "native-separate-v1"
    && vm.os_target === "macos922"
    && vm.newworld_boot_role === "installed"
    && currentSystemArchitecture(vm) !== "newclassic";
}

function renderUnclassicPage(vm: VmProfile, running: boolean, context: SettingsRenderContext): string {
  const locked = running ? "disabled" : "";
  const eligible = isUnclassicEligible(vm);
  const tooLittleRam = vm.ram_mb < MIN_UNCLASSIC_RAM_MB;
  const enabled = Boolean(vm.unclassic?.enabled);
  const runtimeAvailable = context.unclassicView?.status
    ? context.unclassicView.status.available
    : context.unclassicRuntimeAvailable;
  const runtimeSection = context.unclassicView ? renderUnclassic(context.unclassicView) : "";

  let perMacControl = "";
  if (enabled) {
    const helpText = running
      ? "Shut down this Mac to change UnClassic."
      : "Linux starts on demand when you open a Linux app. Turning off UnClassic keeps your files and shortcuts. The UnClassic volume uses the second disk slot when no CD or removable disk is attached.";
    const warnings: string[] = [];
    if (!eligible) {
      warnings.push(`<div class="setup-callout" role="status" style="margin-top: 10px;">UnClassic is turned on, but this Mac is no longer eligible (requires an installed Mac OS 9.2.2 New World Mac with Coherent Memory). Turn off UnClassic or restore eligibility.</div>`);
    }
    if (tooLittleRam) {
      warnings.push(`<div class="settings-editor-link-row" style="margin-top: 10px;">
          <p class="ss-text-muted" style="margin: 0;">This Mac has ${vm.ram_mb} MB of Mac Memory, below the ${MIN_UNCLASSIC_RAM_MB} MB minimum for UnClassic. Raise Mac Memory so Linux apps have enough room to open.</p>
          <button type="button" class="btn btn-secondary btn-sm" data-action="switch-section" data-section="memory">Mac Memory…</button>
        </div>`);
    }
    if (runtimeAvailable === false) {
      warnings.push(`<div class="setup-callout" role="status" style="margin-top: 10px;">The UnClassic Linux Runtime is not installed. Install it below, or turn off UnClassic to start this Mac without Linux apps.</div>`);
    }
    if (vm.exchange_disk) {
      warnings.push(`<div class="setup-callout" role="status" data-unclassic-slot-notice style="margin-top: 10px;">A removable disk currently occupies the second disk slot, so the UnClassic volume is not mounted at startup. Shortcuts copied onto your Mac startup disk still launch UnClassic normally. Disconnect the removable disk before the next start to mount the UnClassic volume.</div>`);
    } else if (vm.runtime_optical_media) {
      warnings.push(`<div class="setup-callout" role="status" data-unclassic-slot-notice style="margin-top: 10px;">
          <div class="settings-editor-link-row">
            <p style="margin: 0;">CD/DVD image “${escapeHtml(context.discLabelFor(vm.runtime_optical_media))}” currently occupies the second disk slot, so the UnClassic volume is not mounted at startup. Shortcuts copied onto your Mac startup disk still launch UnClassic normally. Eject the disc, then start this Mac from SheepStation to mount the UnClassic volume.</p>
            <button type="button" class="btn btn-secondary btn-sm" data-action="switch-section" data-section="optical">CD/DVD…</button>
          </div>
        </div>`);
    }
    perMacControl = `<div class="unclassic-mac-card">
        <label class="unclassic-toggle-row" for="setting-unclassic">
          <span class="unclassic-toggle-copy">
            <strong>Enable UnClassic on this Mac</strong>
            <span class="ss-text-muted" id="unclassic-help">${helpText}</span>
          </span>
          <input type="checkbox" class="unclassic-switch" id="setting-unclassic" role="switch" aria-describedby="unclassic-help" checked ${locked} />
        </label>
        ${warnings.join("")}
      </div>`;
  } else if (!eligible) {
    perMacControl = `<div class="unclassic-mac-card"><p class="ss-text-muted">UnClassic requires an installed Mac OS 9.2.2 New World Mac with Coherent Memory.</p></div>`;
  } else if (tooLittleRam) {
    perMacControl = `<div class="unclassic-mac-card">
        <div class="settings-editor-link-row">
          <p class="ss-text-muted" style="margin: 0;">UnClassic requires at least ${MIN_UNCLASSIC_RAM_MB} MB of Mac Memory (this Mac has ${vm.ram_mb} MB). Increase Mac Memory to ${MIN_UNCLASSIC_RAM_MB} MB or more before turning UnClassic on.</p>
          <button type="button" class="btn btn-secondary btn-sm" data-action="switch-section" data-section="memory">Mac Memory…</button>
        </div>
      </div>`;
  } else if (runtimeAvailable === false) {
    perMacControl = `<div class="unclassic-mac-card"><p class="ss-text-muted">Install the optional UnClassic Linux Runtime below to enable Debian 13 apps on this Mac.</p></div>`;
  } else if (runtimeAvailable === true) {
    const helpText = running
      ? "Shut down this Mac to change UnClassic."
      : "Linux starts on demand when you open a Linux app. Turning off UnClassic keeps your files and shortcuts. The UnClassic volume uses the second disk slot when no CD or removable disk is attached.";
    perMacControl = `<div class="unclassic-mac-card">
        <label class="unclassic-toggle-row" for="setting-unclassic">
          <span class="unclassic-toggle-copy">
            <strong>Enable UnClassic on this Mac</strong>
            <span class="ss-text-muted" id="unclassic-help">${helpText}</span>
          </span>
          <input type="checkbox" class="unclassic-switch" id="setting-unclassic" role="switch" aria-describedby="unclassic-help" ${locked} />
        </label>
      </div>`;
  } else {
    perMacControl = `<div class="unclassic-mac-card"><p class="ss-text-muted">Checking UnClassic Linux Runtime status…</p></div>`;
  }

  return `<div class="unclassic-page">${perMacControl}${runtimeSection}</div>`;
}

function renderHardwarePageContent(vm: VmProfile, running: boolean, page: string, context: SettingsRenderContext): string {
  const locked = running ? "disabled" : "";
  const shutdown = running ? '<p class="configuration-lock-note">Shut down this Mac to change these settings.</p>' : "";
  switch (page) {
    case "general": return `
      <p>Give this Mac a name to identify it in the Mac List.</p>
      <div class="form-group"><label for="setting-name">Mac Name</label>
        <input class="input" id="setting-name" value="${escapeAttr(vm.name)}" /></div>
      <div class="form-group"><label for="setting-description">Notes</label>
        <textarea class="input" id="setting-description" rows="4">${escapeHtml(vm.description || "")}</textarea></div>
      ${renderMachineTypeControl(vm, running, context.machineType)}
      <p class="ss-text-muted">${vm.machine_target === "newworld" ? "New World PowerPC · Mac OS 9.2.2 target" : "Old World Power Macintosh · advanced setup"}</p>`;
    case "unclassic": return renderUnclassicPage(vm, running, context);
    case "automation": return renderMacAutomationPage(vm, running, context.mcpControlStatus ?? null);
    case "memory": return `${running
      ? (vm.machine_target === "newworld"
        ? '<p class="configuration-lock-note">Mac Memory changes take effect on next restart. Shut down this Mac to change Virtual Memory.</p>'
        : '<p class="configuration-lock-note">Mac Memory changes take effect on next restart.</p>')
      : ""}
      <p class="settings-editor-purpose">Memory is reserved for this Mac when it starts.</p>
      <div class="form-group"><label for="setting-ram">Mac Memory</label>
        <select class="input" id="setting-ram" ${vm.machine_target === "newworld" ? 'aria-describedby="ram-help"' : ""}>
          ${renderRamOptions(vm, context.vmPolicies?.ram)}
        </select>
        ${renderRamHelp(vm, context.vmPolicies?.ram)}
      </div>
      ${vm.machine_target === "newworld" ? `<div class="form-group"><label for="setting-guest-vm">Virtual Memory</label>
        <select class="input" id="setting-guest-vm" aria-describedby="guest-vm-help" ${locked}>
          ${renderGuestVmOptions(vm, context.vmPolicies?.ram?.guestVm)}
        </select>
        ${renderGuestVmHelp(context.vmPolicies?.ram?.guestVm)}
      </div>` : ""}`;
    case "pram": {
      const state = nativeNvramSettingState(vm);
      return `${shutdown}<div class="form-group"><label for="setting-native-nvram">${NATIVE_NVRAM_SETTING_LABEL}</label>
        <select class="input" id="setting-native-nvram" aria-describedby="native-nvram-help" ${running || state.kind === "unavailable" ? "disabled" : ""}>
          <option value="on" ${state.kind === "on" ? "selected" : ""}>On (recommended)</option>
          <option value="off" ${state.kind === "on" ? "" : "selected"}>Off</option>
        </select><p class="ss-text-muted" id="native-nvram-help">${escapeHtml(nativeNvramHelp(state))}</p>
        ${vm.native_nvram_device ? `<button class="btn btn-secondary" data-action="reset-native-nvram" data-id="${escapeAttr(vm.id)}" aria-describedby="native-nvram-reset-note" ${locked}>Reset PRAM...</button>
        <p class="ss-text-muted" id="native-nvram-reset-note">${running ? "Shut down this Mac to reset PRAM." : "Archives the saved PRAM and starts fresh. If a reset was interrupted, this resumes it."}</p>` : ""}
      </div>`;
    }
    case "system-disk": return vm.machine_target === "newworld"
      ? renderSettingsSectionContent(vm, running, "storage", { ...context, storageScope: "system" })
      : `<p>Drive 1 is this Mac’s system disk.</p>
        <div class="form-group"><span class="form-label">Disk image</span><span class="file-path">${escapeHtml(systemDiskPath(vm) || "No system disk attached")}</span></div>
        <button class="btn btn-secondary" data-action="switch-section" data-section="storage">Manage System Disk…</button>`;
    case "work-disk": return vm.machine_target === "newworld" && hasPersistentNewWorldDisk(vm) && newWorldInstallPhase(vm) === "installed"
      ? renderSettingsSectionContent(vm, running, "storage", { ...context, storageScope: "work" })
      : renderWritableVolumesGroup(vm, running, context);
    case "storage": return renderSettingsSectionContent(vm, running, "storage", { ...context, storageScope: "recovery" });
    case "optical": {
      const unclassicHoldsSlot = Boolean(running && context.unclassicDiskAttached);
      const opticalBlocked = usesOs93SetupCd(vm) || Boolean(vm.exchange_disk) || unclassicHoldsSlot;
      const installer = startupInstallerPath(vm);
      const discLabel = usesOs93SetupCd(vm)
        ? (vm.os93_setup === "checking" ? "Eject the Apple CD in Finder if present." : "OS 9.3 setup CD (eject in Finder)")
        : vm.runtime_optical_media
        ? context.discLabelFor(vm.runtime_optical_media)
        : installer
          ? `Startup disc · ${context.discLabelFor(installer)}`
          : unclassicHoldsSlot
            ? "In use by UnClassic volume"
            : "No disc inserted";
      const opticalNote = usesOs93SetupCd(vm)
        ? "Eject the Apple CD in Finder if present."
        : vm.exchange_disk
        ? "Disconnect the removable disk before inserting a disc."
        : unclassicHoldsSlot
          ? refusalText("opticalUnclassicDiskHolds").consequence
          : "While running, eject the disc inside Mac OS before releasing it here.";
      return `
      <p>Insert or release a read-only CD image.</p>
      <div class="form-group"><span class="form-label">CD/DVD image</span><span class="file-path">${escapeHtml(discLabel)}</span></div>
      ${vm.storage_topology === "native-separate-v1" && newWorldInstallPhase(vm) === "installed" ? `
        <div class="hardware-page-actions">
          <button class="btn btn-secondary" data-action="insert-runtime-optical" data-id="${escapeAttr(vm.id)}" ${opticalBlocked ? "disabled" : ""}>Insert Disc…</button>
          <button class="btn btn-secondary" data-action="show-catalog" data-id="${escapeAttr(vm.id)}" ${opticalBlocked ? "disabled" : ""}>Software Library…</button>
          <button class="btn btn-secondary" data-action="eject-runtime-optical" data-id="${escapeAttr(vm.id)}" ${!usesOs93SetupCd(vm) && vm.runtime_optical_media ? "" : "disabled"}>Eject Disc</button>
        </div>
        <p class="ss-text-muted"${unclassicHoldsSlot && !vm.exchange_disk ? ' role="status" data-unclassic-slot-notice' : ""}>${escapeHtml(opticalNote)}</p>
        ${!usesOs93SetupCd(vm) && vm.unclassic?.enabled && vm.runtime_optical_media ? '<p class="ss-text-muted" role="status" data-unclassic-slot-notice>To mount the UnClassic volume, eject the disc and start this Mac from SheepStation with the second disk slot free. Shortcuts copied onto your Mac startup disk still launch UnClassic normally.</p>' : ""}` : `
        <p class="ss-text-muted">This Mac selects its boot disc before starting.</p>
        <button class="btn btn-secondary" data-action="switch-section" data-section="system-disk">Choose Startup Disc…</button>`}
      ${renderGuestToolsGroup(vm, running, context.guestTools)}`;
    }
    case "guest-services": return renderGuestServices(context.diskService, running);
    case "shared-folder": {
      if (vm.disposable) {
        return `<div class="setup-callout" role="note" data-spare-shared-folder-notice>
          <strong>Disabled on a disposable Spare Mac.</strong>
          <p>Shared Folders and host clipboard sharing stay off on a disposable Spare Mac so files on your computer are not exposed to the copy.</p>
        </div>`;
      }
      const primary = getPref("extfs");
      const hasPrimary = Boolean(primary && primary !== "false");
      const extraRoots = getPrefs("extfs_root")
        .map(parseExtfsRootSpec)
        .filter((r): r is NonNullable<typeof r> => r !== null);
      return `<p>The main folder appears on the Mac’s desktop as a disk called <strong>Unix</strong> after the next start. Shut this Mac down to change it.</p>
      <div class="form-group"><span class="form-label">Main shared folder</span><span class="file-path">${escapeHtml(hasPrimary ? primary : "None selected")}</span></div>
      <div class="hardware-page-actions"><button class="btn btn-secondary" data-action="pick-setting-extfs" ${locked}>Choose Shared Folder…</button>
      ${hasPrimary ? `<button class="btn btn-secondary" data-action="disconnect-setting-extfs" ${locked}>Disconnect</button>` : ""}</div>
      <p class="ss-text-muted">Use a dedicated folder: the guest can directly change or delete its files, including files reached through symlinks. Classic resource forks and Finder metadata may not survive.</p>
      <div class="form-group">
        <span class="form-label">More Shared Folders</span>
        <p class="ss-text-muted">Add or remove these at any time, even while the Mac is running. They appear inside the <strong>Unix</strong> disk. Close any open files inside a folder before removing it.</p>
        ${extraRoots.length === 0
          ? '<p class="ss-text-muted">No other shared folders.</p>'
          : `<ul class="settings-list" id="extfs-roots-list">${extraRoots.map((root) => `
            <li class="settings-list-row" style="display:flex;justify-content:space-between;align-items:center;gap:8px;padding:4px 0;">
              <div style="flex:1;min-width:0"><strong>${escapeHtml(root.label)}</strong> · <span class="ss-text-muted">${root.readOnly ? "Read-only" : "Read/Write"}</span><div class="file-path">${escapeHtml(root.path)}</div></div>
              <button class="btn btn-secondary" data-action="remove-extfs-root" data-path="${escapeAttr(root.path)}">Remove</button>
            </li>`).join("")}</ul>`}
        <div class="hardware-page-actions">
          <button class="btn btn-secondary" data-action="add-extfs-root">Add Shared Folder…</button>
          <button class="btn btn-secondary" data-action="add-extfs-root-ro">Add Read-Only Folder…</button>
        </div>
      </div>
      <div class="form-group"><label for="setting-noclipboard">Clipboard Sharing</label>
        <select class="input" id="setting-noclipboard" ${locked}><option value="false" ${getPref("noclipboard") !== "true" ? "selected" : ""}>On (bidirectional)</option><option value="true" ${getPref("noclipboard") === "true" ? "selected" : ""}>Off</option></select>
        <p class="ss-text-muted">Shares text between macOS and Classic Mac OS. Basic Mac Roman text is verified; images and styled text remain unverified. Requires shutdown before changing.</p>
      </div>`;
    }
    case "compatibility": return `${shutdown}
      ${renderMachineCapabilityControl(vm, running, context.machineCapability)}
      <div class="form-group"><span class="form-label">Mac ROM</span>
        <span class="file-path">${escapeHtml(vm.machine_target === "newworld" ? vm.rom_override || "Automatic from the selected boot CD or system disk" : vm.rom_path || "Not set")}</span>
        <div class="hardware-page-actions"><button class="btn btn-secondary" data-action="pick-setting-rom" ${locked}>Choose ROM…</button>
          ${vm.rom_override ? `<button class="btn btn-secondary" data-action="clear-setting-rom-override" ${locked}>Use Boot Media ROM</button>` : ""}</div>
      </div>
      <div class="form-group"><label for="setting-sdlrender">Drawing</label>
        <select class="input" id="setting-sdlrender" ${locked}><option value="" ${getPref("sdlrender") ? "" : "selected"}>Automatic (recommended)</option><option value="software" ${getPref("sdlrender") === "software" ? "selected" : ""}>Software</option></select>
        <p class="ss-text-muted">Try software drawing if the picture tears, flickers, or shows the wrong colours.</p>
      </div>`;
    default: return renderSettingsSectionContent(vm, running, page, context);
  }
}

/** Configured values only. These are not activity or connectivity measurements. */
export function unclassicSummary(vm: VmProfile, unclassicRuntimeAvailable?: boolean | null): string {
  const enabled = Boolean(vm.unclassic?.enabled);
  if (!isUnclassicEligible(vm) && !enabled) return "Unavailable";
  if (vm.ram_mb < MIN_UNCLASSIC_RAM_MB && !enabled) return `Needs ${MIN_UNCLASSIC_RAM_MB} MB`;
  if (unclassicRuntimeAvailable === false && !enabled) return "Not installed";
  if (enabled) {
    return vm.exchange_disk || vm.runtime_optical_media ? "On · Slot in use" : "On";
  }
  return "Off";
}

export function hardwareSummary(
  vm: VmProfile,
  page: string,
  discLabelFor: (path: string) => string = fileName,
  unclassicRuntimeAvailable?: boolean | null,
  unclassicDiskAttached = false,
): string {
  switch (page) {
    case "general": return vm.name;
    case "memory": {
      if (vm.machine_target !== "newworld") return `${vm.ram_mb} MB`;
      const choice = guestVmChoice(vm);
      const vmLabel = choice === "on"
        ? "Virtual Memory On"
        : choice === "off"
          ? "Virtual Memory Off"
          : "Follow Mac OS";
      return `${vm.ram_mb} MB · ${vmLabel}`;
    }
    case "system-disk": return systemDiskPath(vm) ? fileName(systemDiskPath(vm)!) : "None";
    case "work-disk": return vm.writable_volumes?.find(volume => volume.kind === "work-disk")?.label || "None";
    case "optical": {
      if (usesOs93SetupCd(vm)) return vm.os93_setup === "checking" ? "Eject the Apple CD in Finder if present." : "OS 9.3 setup CD (eject in Finder)";
      if (vm.runtime_optical_media) return discLabelFor(vm.runtime_optical_media);
      const installer = startupInstallerPath(vm);
      if (installer) return `Startup disc · ${discLabelFor(installer)}`;
      return unclassicDiskAttached ? "In use by UnClassic" : "No disc";
    }
    case "shared-folder": {
      const folder = getPref("extfs");
      const hasPrimary = Boolean(folder && folder !== "false");
      const extra = getPrefs("extfs_root").map(parseExtfsRootSpec).filter((r): r is NonNullable<typeof r> => r !== null);
      if (extra.length === 0) return hasPrimary ? fileName(folder) : "None";
      if (!hasPrimary && extra.length === 1) return extra[0].label;
      return `${(hasPrimary ? 1 : 0) + extra.length} folders`;
    }
    case "display": {
      const hostedSuffix = vm.hosted_opengl ? " · Hosted OpenGL" : "";
      if (vm.machine_target === "newworld") {
        const adapter = currentGraphicsAdapter(vm);
        if (adapter === "r100") return "ATI Radeon R100 · 640 × 480";
        if (adapter === "rage128") return "ATI Rage 128 Pro";
        if (adapter === "sheepstation") {
          const res = (getPref("screen") || vm.screen).replace("win/", "").replace("/", " × ");
          return `${res} · SheepStation Display${hostedSuffix}`;
        }
      }
      return `${(getPref("screen") || vm.screen).replace("win/", "").replace("/", " × ")}${vm.machine_target === "newworld" ? hostedSuffix : ""}`;
    }
    case "network": return getPref("ether") === "slirp" ? "Internet (NAT)" : getPref("ether") ? "VDE Bridge" : "None";
    case "sound": return getPref("nosound") === "true" ? "Off" : "On";
    case "pram": { const state = nativeNvramSettingState(vm); return state.kind === "unavailable" ? "Unavailable" : state.kind === "on" ? "Remembered" : "Off"; }
    case "unclassic": return unclassicSummary(vm, unclassicRuntimeAvailable);
    case "automation": return vm.allow_mcp_automation ? "On" : "Off";
    case "advanced": return currentSystemArchitecture(vm) === "newclassic" ? "New Classic" : "";
    default: return "";
  }
}
