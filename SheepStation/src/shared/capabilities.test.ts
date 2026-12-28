import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import buildUiTestSh from "../../test/webview/build-ui-test.sh?raw";
import tauriConfRaw from "../../src-tauri/tauri.conf.json?raw";
import tauriUiTestConfRaw from "../../src-tauri/tauri.ui-test.conf.json?raw";
import generatedCapabilitiesRaw from "../../src-tauri/gen/schemas/capabilities.json?raw";

const capabilityModules = import.meta.glob<string>("../../src-tauri/capabilities/*.json", {
  eager: true,
  query: "?raw",
  import: "default",
});

const EXPECTED_CAPABILITY_IDS = [
  "app-settings",
  "configuration",
  "help",
  "inspector",
  "main",
  "runs",
  "setup-assistant",
] as const;

const FORBIDDEN_UNUSED_PERMISSIONS = [
  "dialog:allow-ask",
  "dialog:allow-message",
  "dialog:allow-save",
  "core:window:allow-create",
  "core:window:allow-set-fullscreen",
  "core:window:allow-set-position",
  "core:window:allow-set-size",
] as const;

// Every place that registers onCloseRequested, keyed by the text that opens its window's branch.
const CLOSE_HANDLER_WINDOWS: ReadonlyArray<[anchor: string, capability: string]> = [
  ["async function guardLibraryCloseWhileMacsRun()", "main"],
  ['if (params.get("appsettings")) {', "app-settings"],
  ['if (params.get("settings")) {', "configuration"],
  ["if (store.isAssistantWindow) {\n    await getCurrentWindow()", "setup-assistant"],
];

const productionSources = import.meta.glob<string>(["../**/*.ts", "!../**/*.test.ts"], {
  eager: true,
  query: "?raw",
  import: "default",
});

interface CapabilityFile {
  identifier: string;
  windows: string[];
  permissions: string[];
}

function loadCapabilities(): Map<string, CapabilityFile> {
  const map = new Map<string, CapabilityFile>();
  for (const [modulePath, raw] of Object.entries(capabilityModules)) {
    const file = modulePath.split("/").pop() ?? "";
    const parsed = JSON.parse(raw) as CapabilityFile;
    map.set(file.replace(/\.json$/, ""), parsed);
  }
  return map;
}

describe("Tauri CSP, split least-privilege capabilities, and window event hygiene", () => {
  it("enforces form-action 'none' in tauri.conf.json CSP", () => {
    const conf = JSON.parse(tauriConfRaw) as {
      app: { security: { csp: string } };
    };
    expect(conf.app.security.csp).toContain("form-action 'none'");
    expect(conf.app.security.csp).toContain("object-src 'none'");
    expect(conf.app.security.csp).toContain("frame-ancestors 'none'");
  });

  it("splits monolithic default.json into 7 least-privilege capability files", () => {
    const caps = loadCapabilities();
    expect(caps.has("default")).toBe(false);
    expect([...caps.keys()].sort()).toEqual([...EXPECTED_CAPABILITY_IDS]);

    for (const [name, cap] of caps) {
      expect(cap.identifier).toBe(name);
      expect(cap.permissions).toContain("core:default");
      for (const forbidden of FORBIDDEN_UNUSED_PERMISSIONS) {
        expect(cap.permissions).not.toContain(forbidden);
      }
      if (name === "main" || name === "setup-assistant") {
        expect(cap.permissions).toContain("core:webview:allow-create-webview-window");
      } else {
        expect(cap.permissions).not.toContain("core:webview:allow-create-webview-window");
      }
    }

    expect(caps.get("runs")?.permissions).toEqual(["core:default"]);
    expect(caps.get("inspector")?.windows).toEqual(["inspector", "inspector-*"]);
    expect(caps.get("inspector")?.permissions).toEqual(["core:default", "dialog:allow-open"]);
    expect(caps.get("configuration")?.windows).toEqual(["configuration-*"]);
    expect(caps.get("help")?.windows).toEqual(["help"]);
  });

  it("keeps tauri.ui-test.conf.json in sync with all 7 capability files plus ui-test-webdriver", () => {
    const uiTestConf = JSON.parse(tauriUiTestConfRaw) as {
      app: { security: { capabilities: Array<string | { identifier: string }> } };
    };
    const stringIds = uiTestConf.app.security.capabilities
      .filter((entry): entry is string => typeof entry === "string")
      .sort();
    expect(stringIds).toEqual([...EXPECTED_CAPABILITY_IDS]);
    expect(stringIds).not.toContain("default");

    const inlineCaps = uiTestConf.app.security.capabilities.filter(
      (entry): entry is { identifier: string; permissions?: string[] } => typeof entry !== "string",
    );
    expect(inlineCaps.map((entry) => entry.identifier)).toEqual(["ui-test-webdriver"]);
    expect(inlineCaps[0].permissions).toContain("core:window:allow-set-size");
    expect(buildUiTestSh).toContain(
      "schema_names=(acl-manifests.json capabilities.json desktop-schema.json macOS-schema.json)",
    );
  });

  it("keeps generated gen/schemas/capabilities.json synced without ui-test-webdriver leakage", () => {
    const generated = JSON.parse(generatedCapabilitiesRaw) as Record<string, CapabilityFile>;
    expect(Object.keys(generated).sort()).toEqual([...EXPECTED_CAPABILITY_IDS]);
    expect(generated["ui-test-webdriver"]).toBeUndefined();
    expect(generated.default).toBeUndefined();
  });

  it("lets every window that registers onCloseRequested destroy itself", () => {
    // Tauri's onCloseRequested wrapper ends an unprevented close with destroy(), so registering a
    // handler without this permission leaves a window whose close button does nothing.
    const registrations: string[] = [];
    for (const [modulePath, source] of Object.entries(productionSources)) {
      for (const match of source.matchAll(/\.onCloseRequested\(/g)) {
        const nearest = CLOSE_HANDLER_WINDOWS
          .map(([anchor, capability]) => ({ at: source.lastIndexOf(anchor, match.index), capability }))
          .filter(({ at }) => at >= 0)
          .sort((a, b) => b.at - a.at)[0];
        registrations.push(nearest?.capability ?? `unmapped: ${modulePath}`);
      }
    }
    // A new registration must be mapped above, not silently attributed to a neighbouring window.
    expect(registrations.sort()).toEqual(CLOSE_HANDLER_WINDOWS.map(([, capability]) => capability).sort());

    const caps = loadCapabilities();
    const generated = JSON.parse(generatedCapabilitiesRaw) as Record<string, CapabilityFile>;
    const lacking = registrations.filter((name) =>
      [caps.get(name), generated[name]].some((cap) => !cap?.permissions.includes("core:window:allow-destroy")),
    );
    expect(lacking).toEqual([]);
  });

  it("guards drainPendingMcpConsents in assistant windows and avoids duplicate developer-tools-changed listeners", () => {
    const mcpStart = mainTs.indexOf("async function drainPendingMcpConsents()");
    const mcpBody = mainTs.slice(mcpStart, mainTs.indexOf("store.hooks =", mcpStart));
    expect(mcpBody).toContain('if (store.isAssistantWindow || store.isSettingsWindow || store.currentView === "app-settings") return;');

    const devToolsListeners = mainTs.match(/listen\("developer-tools-changed"/g) ?? [];
    expect(devToolsListeners).toHaveLength(1);
  });
});
