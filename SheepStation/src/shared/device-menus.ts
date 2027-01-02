import { usesOs93SetupCd } from "./os93-setup.ts";
/**
 * What one device's menu contains: its whole lifecycle in one place.
 *
 * The point is that hardware exclusivity stops being a dead button explained in a distant
 * paragraph. When a device cannot be used, its menu opens anyway and says why at the moment
 * the user asks -- which is the only moment the answer is useful.
 *
 * **The parent stays enabled and the items are disabled**, never the other way round. A
 * disabled parent submenu cannot be opened on macOS, so an explanation inside one is
 * unreachable by construction. Apple's own menus use the same shape: "No Recent Items", "No
 * networks found".
 *
 * Scoped honestly. Optical eligibility is ready for exactly one storage topology of four --
 * widening it is launch-path work, not something a menu can grant -- so for the other three
 * this menu is an explanation rather than a control. Promising more would relocate the dead
 * buttons rather than remove them. See the IA spec, sections 3.9.3 and 3.9.4.
 */
import { escapeAttr, escapeHtml } from "./escape.ts";
import { REFUSALS, type RefusalKey } from "./refusals.ts";
import { opticalDeviceReadiness } from "./vm-state.ts";
import type { VmProfile } from "./ipc-types.ts";

export interface DeviceMenuItem {
  label: string;
  /** The `data-action` this routes to, or null for an explanation row. */
  action: string | null;
  enabled: boolean;
  /** True for the leading disabled row that says why the rest is unavailable. */
  explanation?: boolean;
  /** Short reason a disabled verb is unavailable, shown as its tooltip (Insert Guest Tools). */
  hint?: string;
}

export type DeviceKind = "system" | "optical" | "work-disk" | "exchange" | "shared-folder";

/** Human name for a device, used in the menu's accessible label. */
export const DEVICE_NAMES: Readonly<Record<DeviceKind, string>> = {
  system: "System Disk",
  optical: "Optical Drive",
  "work-disk": "Work Disk",
  exchange: "Removable Disk",
  "shared-folder": "Shared Folder",
};

/**
 * Every device menu ends with the way into the settings that own it.
 *
 * Clicking a device should be able to answer "what IS this thing", not only "what can I do
 * with it right now" -- and the answer lives in Configuration, so the menu points there
 * rather than restating it. This is a route, not a second copy: the one-surface rule in the
 * IA spec governs controls, not navigation.
 */
export function deviceSettingsRoute(kind: DeviceKind): { label: string; action: string } {
  const routes: Record<DeviceKind, { label: string; action: string }> = {
    system: { label: "Drive 1 Settings…", action: "open-system-disk-settings" },
    "work-disk": { label: "Drive 2 Settings…", action: "open-work-disk-settings" },
    optical: { label: "CD/DVD Settings…", action: "open-optical-settings" },
    exchange: { label: "Drive 2 · Removable Disk Settings…", action: "open-work-disk-settings" },
    "shared-folder": { label: "Shared Folder Settings…", action: "open-shared-folder-settings" },
  };
  return routes[kind];
}

export interface DeviceMenuView {
  running: boolean;
  hasWorkDisk: boolean;
  workDiskOnTheMac: boolean;
  writableVolumesSupported: boolean;
  unclassicDiskAttached?: boolean;
  transientDiscAttached?: boolean;
  /**
   * "Insert SheepStation Disc" readiness from shared/guest-tools.ts (`guestToolsReadiness`), passed in
   * rather than imported, because that module imports this one. Absent means not checked yet:
   * the item shows, disabled.
   */
  guestTools?: { enabled: boolean; reason: string | null; updateAvailable?: boolean };
}

/** Which refusal explains this device's unavailability, or null when it is available. */
export function opticalRefusalKey(vm: VmProfile, unclassicDiskAttached = false): RefusalKey | null {
  if (usesOs93SetupCd(vm)) return "opticalSetup";
  const readiness = opticalDeviceReadiness(vm);
  if (!readiness.ready) {
    return readiness.reason === "oldworld"
      ? "opticalOldWorld"
      : "opticalNotInstalled";
  }
  if (vm.exchange_disk) return "opticalExchangeDiskHolds";
  if (unclassicDiskAttached) return "opticalUnclassicDiskHolds";
  return null;
}

export function deviceMenuItems(
  kind: DeviceKind,
  vm: VmProfile,
  view: DeviceMenuView,
): DeviceMenuItem[] {
  if (kind === "optical") {
    const refusal = opticalRefusalKey(vm, Boolean(view.running && view.unclassicDiskAttached));
    const usable = refusal === null;
    const items: DeviceMenuItem[] = [];
    if (refusal) {
      items.push({
        label: REFUSALS[refusal].consequence,
        action: null,
        enabled: false,
        explanation: true,
      });
    }
    items.push(
      { label: "Insert Disc…", action: "insert-runtime-optical", enabled: usable },
      { label: "Software Library…", action: "show-catalog", enabled: usable },
      // A folder of Mac files is a first-class input to staging -- the drop path always
      // took one -- but the file picker cannot select a folder, so it needs its own door.
      { label: "Insert Folder…", action: "insert-software-folder", enabled: usable },
      // #3757 / #434: Coherent NewWorld uses ATAPI-first when slot 1 is free and
      // transient read-only `.Disk` fallback when slot 1 is occupied.
      {
        label: view.guestTools?.enabled && view.guestTools?.updateAvailable
          ? "Insert SheepStation Disc (Update Available)"
          : "Insert SheepStation Disc",
        action: "insert-guest-tools",
        enabled: Boolean(view.guestTools?.enabled),
        ...(view.guestTools?.reason ? { hint: view.guestTools.reason } : {}),
      },
      ...(view.transientDiscAttached
        ? [{
            label: "Detach SheepStation Disc",
            action: "detach-transient-sheepstation-disc",
            enabled: true,
          }]
        : []),
      {
        label: "Eject Disc",
        action: "eject-runtime-optical",
        enabled: usable && Boolean(vm.runtime_optical_media),
      },
    );
    return items;
  }

  if (kind === "system") {
    // The boot disk is not something you insert or eject; what a user can actually do with it
    // is back it up and look at how it is configured.
    return [
      { label: "Back Up Now\u2026", action: "backup-disk", enabled: !view.running },
      ...(view.running
        ? [{
            label: "Shut this Mac down to back up its disk.",
            action: null,
            enabled: false,
            explanation: true as const,
          }]
        : []),
    ];
  }

  if (kind === "exchange") {
    const present = Boolean(vm.exchange_disk);
    if (!present) {
      return [{
        label: "No removable disk is connected to this Mac.",
        action: null,
        enabled: false,
        explanation: true,
      }];
    }
    // Host access to this disk is stopped-only, which is the whole difference between it and
    // a Work Disk -- so say that rather than offering three verbs that refuse.
    if (view.running) {
      return [{
        label: "Shut this Mac down to move files on or off the removable disk.",
        action: null,
        enabled: false,
        explanation: true,
      }];
    }
    return [
      { label: "Import File\u2026", action: "import-exchange-file", enabled: true },
      { label: "Export File\u2026", action: "export-exchange-file", enabled: true },
      { label: "Disconnect", action: "disconnect-exchange-disk", enabled: true },
    ];
  }

  if (kind === "work-disk") {
    // Deliberately independent of everything above: a Work Disk takes no drive and no
    // connection, so "a disc is in the drive" is not a reason to disable any of this, and it
    // is offered while the Mac is stopped as well as running.
    if (!view.writableVolumesSupported) {
      return [{
        label: "This Mac cannot use a Work Disk.",
        action: null,
        enabled: false,
        explanation: true,
      }];
    }
    return [
      {
        label: view.hasWorkDisk ? "Attach Work Disk" : "Create Work Disk…",
        action: "work-disk-attach",
        enabled: !view.workDiskOnTheMac,
      },
      {
        label: "Attach Writable Disk Image…",
        action: "attach-writable-disk-image",
        enabled: true,
      },
      { label: "Detach Work Disk", action: "work-disk-detach", enabled: view.workDiskOnTheMac },
    ];
  }

  // Shared folder: a stopped-only setting. Rather than a submenu whose only state a running
  // user ever sees is grey, it says so and keeps the one verb that is always safe.
  const items: DeviceMenuItem[] = [];
  if (view.running) {
    items.push({
      label: REFUSALS.sharedFolderRunning.consequence,
      action: null,
      enabled: false,
      explanation: true,
    });
  }
  items.push({ label: "Choose Shared Folder…", action: "pick-setting-extfs", enabled: !view.running });
  return items;
}

/** The mechanism line for a device menu, or null when there is nothing being refused. */
export function deviceMenuMechanism(kind: DeviceKind, vm: VmProfile, view: DeviceMenuView): string | null {
  if (kind === "optical") {
    const refusal = opticalRefusalKey(vm, Boolean(view.running && view.unclassicDiskAttached));
    return refusal ? REFUSALS[refusal].mechanism : null;
  }
  if (kind === "shared-folder" && view.running) return REFUSALS.sharedFolderRunning.mechanism;
  return null;
}

/**
 * A device's menu, with the route into the settings that own it appended.
 *
 * Every device readout is clickable and every one of them can answer "what IS this thing",
 * not only "what can I do with it right now" -- which is the half a status lamp could never
 * carry on its own.
 */
export function deviceMenu(
  kind: DeviceKind,
  vm: VmProfile,
  view: DeviceMenuView,
): DeviceMenuItem[] {
  const route = deviceSettingsRoute(kind);
  return [
    ...deviceMenuItems(kind, vm, view),
    { label: route.label, action: route.action, enabled: true },
  ];
}

/**
 * The menu's inner HTML, ready for `openContextMenu` in main.ts.
 *
 * Every row is a `menuitem` to assistive technology, including the ones a sighted user reads but
 * cannot choose. Before this, an unavailable verb was a bare `<button disabled>` inside
 * `role="menu"`: a screen reader met a "button" where the menu promised items, and the muted
 * mechanism line was a plain `<div>` with no role at all, so menu navigation skipped it.
 * Unavailable rows are `aria-disabled` rather than absent, matching the explanation row, so the
 * reason a device cannot be used is still read out.
 *
 * Not changed: focus stops. `openContextMenu` focuses only `[data-action]:not([disabled])`, so
 * arrow keys still skip disabled verbs and the explanation, exactly as before. The
 * `data-menu-explanation` hook and the `data-action` values are what the tour spec reads.
 */
export function renderDeviceMenuHtml(
  items: readonly DeviceMenuItem[],
  mechanism: string | null,
  vmId: string,
): string {
  return items
    .map((item) => item.explanation
      ? `<div class="context-menu__explanation" role="menuitem" aria-disabled="true" data-menu-explanation>${escapeHtml(item.label)}</div>`
      : `<button class="context-menu__item" role="menuitem" data-action="${escapeAttr(item.action || "")}" data-id="${escapeAttr(vmId)}" ${item.enabled ? "" : 'disabled aria-disabled="true"'}${item.hint ? ` title="${escapeAttr(item.hint)}" aria-description="${escapeAttr(item.hint)}"` : ""}>${escapeHtml(item.label)}</button>`)
    .join("")
    + (mechanism ? `<div class="context-menu__mechanism" role="menuitem" aria-disabled="true">${escapeHtml(mechanism)}</div>` : "");
}

/** Refresh only the UI owned by writable-volume status in a live Console. */
export function updateConsoleWorkDisk(
  root: Pick<Document, "querySelector">,
  label: string,
  refreshOpenMenu: () => void,
  syncMacMenu: () => void,
): void {
  const readout = root.querySelector("[data-console-work-disk-status]");
  if (readout && readout.textContent !== label) readout.textContent = label;
  refreshOpenMenu();
  syncMacMenu();
}

/**
 * The word a device readout in the Console status bar shows for its activity.
 *
 * The lamp beside it changes colour; this word is the text equivalent, so the state is never
 * carried by colour alone. It sits inside the device's button, so it is also part of that
 * button's accessible name ("System Disk system.dsk · Reading"). main.ts must not override the
 * name with an `aria-label`: the one it used to set replaced the visible device name and file,
 * and called a Removable Disk an "Exchange disk".
 *
 * Deliberately not a live region: the poll runs every 250 ms, and announcing each change would
 * talk over everything else. The word is read when the user reaches the button.
 */
export function deviceActivityText(active: boolean, writing: boolean): "Reading" | "Writing" | "Idle" {
  return active ? (writing ? "Writing" : "Reading") : "Idle";
}
