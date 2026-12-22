import { describe, expect, it } from "vitest";
// Read as text through Vite rather than node:fs, so the suite keeps needing no Node types
// and stays runnable in the same plain-Node environment as the rest of the unit gate.
import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import libraryViewTs from "../library/library-view.ts?raw";
import mainRs from "../../src-tauri/src/main.rs?raw";
import menusRs from "../../src-tauri/src/commands/menus.rs?raw";
import {
  APP_GLOBAL_MENU_IDS,
  GUEST_ONLY_MENU_IDS,
  MENU_COMMANDS,
  NON_ROUTING_MENU_IDS,
  PANEL_ONLY_BY_DESIGN,
  SDL3_RUNNING_PANEL_ACTIONS,
  actionForMenuCommand,
  libraryMenuAction,
} from "./menu-commands.ts";


describe("menu / toolbar parity", () => {
  it("runs only Library-level actions without a selected Mac or during startup", () => {
    expect(libraryMenuAction("file.import")).toBe("import-prefs");
    expect(libraryMenuAction("file.newmac")).toBe("wizard");
    expect(libraryMenuAction("help.acknowledgements")).toBe("show-acknowledgements");
    expect(libraryMenuAction("help.faq")).toBe("show-help");
    expect(libraryMenuAction("app.settings")).toBe("open-app-settings");
    for (const command of [null, "mac.delete", "mac.start", "app.quit", "unknown.action"]) {
      expect(libraryMenuAction(command)).toBeUndefined();
    }
  });
  it("gives every running-Mac panel verb a menu equivalent unless panel-only by design", () => {
    const routed = new Set(Object.values(MENU_COMMANDS));
    const missing = SDL3_RUNNING_PANEL_ACTIONS
      .filter((action) => !routed.has(action))
      .filter((action) => !PANEL_ONLY_BY_DESIGN.includes(action));
    expect(missing).toEqual([]);
  });

  it("lists actions for every verb the SDL3 running panel renders", () => {
    const start = libraryViewTs.indexOf('<section class="sdl3-running-panel"');
    const detailStart = libraryViewTs.lastIndexOf('<div class="detail-header">', start);
    const panelEnd = libraryViewTs.indexOf("</section>", start);
    const runningPanel = libraryViewTs.slice(detailStart, panelEnd);
    expect(runningPanel.length).toBeGreaterThan(100);
    const rendered = new Set(
      [...runningPanel.matchAll(/data-action="\$\{[^}]*\}"|data-action="([a-z0-9-]+)"/g)]
        .map((m) => m[1])
        .filter((a): a is string => Boolean(a)),
    );
    const undeclared = [...rendered].filter((a) => !SDL3_RUNNING_PANEL_ACTIONS.includes(a));
    expect(undeclared).toEqual([]);
  });

  it("routes every menu id declared in the Rust menu", () => {
    // Every id built with MenuItemBuilder::with_id, minus the ones the backend handles before
    // any window sees them. An id with no route is a menu item that does nothing.
    const declared = [...mainRs.matchAll(/MenuItemBuilder::with_id\(\s*"([^"]+)"/g)].map((m) => m[1]);
    expect(declared.length).toBeGreaterThan(5);
    const unrouted = declared.filter(
      (id) => !APP_GLOBAL_MENU_IDS.includes(id)
        && !NON_ROUTING_MENU_IDS.includes(id)
        && !(id in MENU_COMMANDS),
    );
    expect(unrouted).toEqual([]);
  });

  it("declares no route for an id the Rust menu never builds (except guest-emitted actions)", () => {
    const menuSources = `${mainRs}\n${menusRs}`;
    const declared = new Set(
      [...menuSources.matchAll(/MenuItemBuilder::with_id\(\s*"([^"]+)"/g)].map((m) => m[1]),
    );
    const orphans = Object.keys(MENU_COMMANDS).filter(
      (id) => !declared.has(id) && !GUEST_ONLY_MENU_IDS.includes(id),
    );
    expect(orphans).toEqual([]);
    expect(actionForMenuCommand("devices.classicsoftware")).toBe("show-classic-software");
  });

  it("lets every routed frontend command through the native namespace gate", () => {
    const namespaces = `${mainRs}\n${menusRs}`.match(/const FRONTEND_MENU_NAMESPACES:[\s\S]*?=\s*&[\s\S]*?;/)?.[0] ?? "";
    const allowed = [...namespaces.matchAll(/"([a-z]+\.)"/g)].map((match) => match[1]);
    expect(allowed.length).toBeGreaterThan(0);
    for (const id of Object.keys(MENU_COMMANDS).filter((id) => !APP_GLOBAL_MENU_IDS.includes(id))) {
      expect(allowed.some((prefix) => id.startsWith(prefix)), id).toBe(true);
    }
  });

  it("never routes an explanation row", () => {
    // They are text, not verbs. Routing one would let a user click the reason.
    for (const id of NON_ROUTING_MENU_IDS) {
      expect(actionForMenuCommand(id), id).toBeUndefined();
    }
  });

  it("resolves a known command and refuses an unknown one", () => {
    expect(actionForMenuCommand("mac.start")).toBe("launch");
    expect(actionForMenuCommand("mac.nonexistent")).toBeUndefined();
  });

  it("wires app.quit confirmation, per-Mac inspector window labels, and escaped focus restore selectors", () => {
    expect(mainTs).toContain('command === "app.quit"');
    expect(mainTs).toContain("confirm_app_quit");
    expect(mainTs).toContain("take_pending_app_quit");
    expect(mainTs).toContain("get_quit_blocking_vm_ids");
    expect(mainTs).toContain("liveRunningIds.length === 0");
    expect(mainTs).toContain("confirmedRunningIds");
    expect(mainRs).toContain("confirm_app_quit,");
    expect(mainRs).toContain("take_pending_app_quit,");
    expect(mainRs).toContain("get_quit_blocking_vm_ids,");
    expect(libraryActionsTs).toMatch(/`inspector-\$\{slug\}-\$\{shortLabelHash\(id\)\}`/);
    expect(libraryActionsTs).not.toContain('WebviewWindow("inspector"');
    expect(mainTs).not.toContain('WebviewWindow("inspector"');
    expect(mainTs).toContain("escapeCssValue(activeAction)");
    expect(mainTs).toContain("escapeCssValue(activeTarget)");
    expect(mainTs).toContain("escapeCssValue(activeMode)");
    expect(mainTs).toContain("escapeCssValue(activeSection)");
  });
});
