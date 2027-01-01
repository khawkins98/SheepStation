/**
 * The menu bar's command table: every native menu id, and the `data-action` it routes to.
 *
 * Data rather than a `switch`, so two properties can be tested instead of hoped for:
 * every menu id reaches a real action, and every toolbar verb has a menu equivalent. The
 * second is the one that can regress silently -- before this table, Fit Window, Activity and
 * the emulator window existed only in the Console toolbar, and Create/Detach Work Disk only
 * in the menu. A verb that lives in one place and not the other is a verb the user cannot
 * rely on. See the IA spec, section 3.9.6.
 *
 * Deliberately a lookup to EXISTING action names rather than new logic: a menu item that
 * reimplemented Force Stop would be a second confirmation path to get wrong.
 */
export const MENU_COMMANDS: Readonly<Record<string, string>> = {
  // File — library-global. These do not act on one Mac.
  "file.newmac": "wizard",
  "file.import": "import-prefs",
  "file.openmac": "show-vm",
  "window.library": "open-mac-list",

  // Machine — every one of these acts on the target Mac.
  "mac.configure": "settings",
  "mac.rename": "rename",
  "mac.duplicate": "duplicate",
  "mac.createspare": "create-spare",
  "mac.showfiles": "reveal",
  "mac.start": "launch",
  // The three power verbs share the Console's decision panel, so the menu opens the same
  // dialog rather than acting silently on a running guest.
  "mac.shutdown": "console-power",
  "mac.restart": "console-power",
  "mac.savesnapshot": "save-snapshot",
  "mac.suspend": "suspend-to-disk",
  "mac.forcestop": "console-power",
  "mac.markinstalled": "mark-installed",
  "mac.bootinstaller": "boot-installer-again",
  "mac.delete": "delete",

  // View — host presentation of the guest surface.
  "view.fullscreen": "toggle-sdl3-fullscreen",
  "view.seamless": "toggle-sdl3-seamless",
  "view.emulatorwindow": "show-guest-window",
  "view.hideemulatorwindow": "hide-guest-window",
  "view.inspector": "open-inspector",

  // Devices — the hardware attached to this Mac.
  "devices.insertdisc": "insert-runtime-optical",
  "devices.softwarelibrary": "show-catalog",
  "devices.classicsoftware": "show-classic-software",
  "devices.insertfolder": "insert-software-folder",
  "devices.ejectdisc": "eject-runtime-optical",
  "devices.workdisk.attach": "work-disk-attach",
  "devices.workdisk.attachimage": "attach-writable-disk-image",
  "devices.workdisk.detach": "work-disk-detach",
  "devices.sharedfolder": "pick-setting-extfs",
  "devices.lockinput": "toggle-sdl3-pointer-grab",
  "devices.release": "release-pointer",

  // Help.
  "help.acknowledgements": "show-acknowledgements",
  "help.bugreport": "bug-report",
  "help.faq": "show-help",
};

/**
 * Verbs the running-Mac panel renders in the Library detail view.
 */
export const SDL3_RUNNING_PANEL_ACTIONS: readonly string[] = [
  "settings",
  "save-snapshot",
  "suspend-to-disk",
  "console-power",
  "show-vm",
  "cancel-queued-start",
  "dismiss-vde-launch-error",
  "toggle-sdl3-resolution-lock",
  "toggle-sdl3-fullscreen",
  "toggle-sdl3-seamless",
  "toggle-sdl3-audio",
  "disconnect-sdl3-mic",
  "disconnect-sdl3-camera",
  "open-display-settings",
  "eject-runtime-optical",
  "insert-runtime-optical",
  "detach-transient-sheepstation-disc",
  "work-disk-attach",
  "capture-sdl3-screenshot",
  "insert-software-folder",
];

/**
 * Running-panel verbs without a one-to-one Tauri Library menu equivalent, and why:
 * - `cancel-queued-start` and `dismiss-vde-launch-error` belong to transient inline callouts.
 * - `toggle-sdl3-resolution-lock`, `toggle-sdl3-audio`, `disconnect-sdl3-mic`,
 *   `disconnect-sdl3-camera`, `open-display-settings`, `detach-transient-sheepstation-disc`,
 *   and `capture-sdl3-screenshot` belong to the running-Mac panel, device menus, and settings.
 */
export const PANEL_ONLY_BY_DESIGN: readonly string[] = [
  "cancel-queued-start",
  "dismiss-vde-launch-error",
  "toggle-sdl3-resolution-lock",
  "toggle-sdl3-audio",
  "disconnect-sdl3-mic",
  "disconnect-sdl3-camera",
  "open-display-settings",
  "detach-transient-sheepstation-disc",
  "capture-sdl3-screenshot",
];

/**
 * Disabled explanation rows inside the Devices submenus. They carry an id because muda
 * requires one, but they are text rather than verbs: a row that says why the rest is grey.
 * Routing one would mean a user could click the explanation.
 */
export const NON_ROUTING_MENU_IDS: readonly string[] = [
  "devices.optical.reason",
  "devices.workdisk.reason",
  "devices.sharedfolder.reason",
];

/**
 * Menu command ids emitted by in-guest tools rather than rendered as separate native menu items.
 * Mac OS 9's `Get Classic Software` Guest Tool emits `devices.classicsoftware` when the user
 * clicks "Choose Software…", opening the unified Software Library directly on Apps & Utilities.
 */
export const GUEST_ONLY_MENU_IDS: readonly string[] = [
  "devices.classicsoftware",
];

/** Menu ids handled by the backend before any window sees them, so they work with none focused. */
export const APP_GLOBAL_MENU_IDS: readonly string[] = [
  "app.settings",
  "app.quit",
  "window.library",
  "file.import",
  "file.newmac",
  "help.acknowledgements",
  "help.faq",
  "view.zoom_in",
  "view.zoom_out",
  "view.zoom_reset",
];

/** Library commands that require no selected Mac, including a cold-window handoff. */
export function libraryMenuAction(command: string | null): string | undefined {
  if (command === "app.settings") return "open-app-settings";
  if (
    command === "file.import"
    || command === "file.newmac"
    || command === "help.acknowledgements"
    || command === "help.faq"
  ) {
    return MENU_COMMANDS[command];
  }
  return undefined;
}

export function actionForMenuCommand(command: string): string | undefined {
  return MENU_COMMANDS[command];
}
