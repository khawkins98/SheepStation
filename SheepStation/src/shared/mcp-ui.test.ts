import { describe, expect, it } from "vitest";
import { renderAppSettings, type AppSettingsContext } from "../settings/app-settings.ts";
import { renderMacAutomationPage } from "../settings/automation-page.ts";
import mainTs from "../main.ts?raw";
import type { McpControlStatus, PendingConsentPrompt, VmProfile } from "./ipc-types.ts";
import {
  MCP_CONSENT_CAPABILITY_LABELS,
  buildMcpClientConfigSnippet,
  formatMcpControlStatusText,
  isMcpControlVisible,
  promptUserForConsent,
  renderConsentPromptBody,
  renderMcpControlBanner,
} from "./mcp-consent.ts";
import { formatSdl3WindowTitle } from "./sdl3-console.ts";

function makeMac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "mac-922",
    name: "Mac OS 9.2.2",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/disk.dsk"],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    allow_mcp_automation: false,
    ...over,
  } as VmProfile;
}

describe("MCP Settings, Consent, Control Banner, and A11y UI", () => {
  it("renders per-Mac automation switch off by default and interactive while running", () => {
    const offHtml = renderMacAutomationPage(makeMac(), true, null);
    expect(offHtml).toContain('id="setting-allow-mcp-automation"');
    expect(offHtml).toContain('role="switch"');
    expect(offHtml).toContain('aria-describedby="mcp-automation-help"');
    expect(offHtml).not.toContain("disabled");
    expect(offHtml).not.toContain("checked");
    expect(offHtml).not.toContain("data-mcp-running-notice");

    const onRunningHtml = renderMacAutomationPage(makeMac({ allow_mcp_automation: true }), true, null);
    expect(onRunningHtml).toContain("checked");
    expect(onRunningHtml).toContain("data-mcp-running-notice");
    expect(onRunningHtml).toContain("Host-side MCP tools are active immediately");
    expect(onRunningHtml).toContain("Shut Down and Start to activate Guest Agent actions (C2)");
  });

  it("renders separate screen-content vs UI-observation consent prompts and all four decisions", () => {
    expect(MCP_CONSENT_CAPABILITY_LABELS.observe_ui).toBe("Observe UI structure");
    expect(MCP_CONSENT_CAPABILITY_LABELS.share_screen).toBe("Share screen content");
    expect(MCP_CONSENT_CAPABILITY_LABELS.run_scripts).toBe("Run AppleScript in Mac OS 9");

    const prompt: PendingConsentPrompt = {
      requestId: "consent-1",
      clientId: "client-a",
      clientName: "Claude Desktop",
      vmId: "mac-922",
      vmName: "Mac OS 9.2.2",
      capability: "share_screen",
      capabilityLabel: "Share screen content",
      title: '"Claude Desktop" wants to share screen content on "Mac OS 9.2.2"',
      body: "This lets Claude Desktop capture images of what is currently on Mac OS 9.2.2's screen.",
      createdAtMs: 1234,
      sessionOnly: false,
    };
    const html = renderConsentPromptBody(prompt);
    expect(html).toContain('id="mcp-consent-desc"');
    expect(html).toContain("Share screen content");
    expect(html).toContain('data-consent-decision="deny"');
    expect(html).toContain('data-consent-decision="deny_session"');
    expect(html).toContain('data-consent-decision="allow_session"');
    expect(html).toContain('data-consent-decision="allow_always"');

    const reading = renderConsentPromptBody({ ...prompt, capability: "read_files", sessionOnly: true });
    expect(reading).toContain("Read files in Mac OS 9");
    expect(reading).toContain('data-consent-decision="deny_session"');
    expect(reading).toContain('data-consent-decision="allow_session"');
    expect(reading).not.toContain("allow_always");

    const scripting = renderConsentPromptBody({ ...prompt, capability: "run_scripts", sessionOnly: true });
    expect(scripting).toContain("Run AppleScript in Mac OS 9");
    expect(scripting).toContain('data-consent-decision="deny_session"');
    expect(scripting).toContain('data-consent-decision="allow_session"');
    expect(scripting).not.toContain("allow_always");
  });

  it("renders accessible active-control banner for active and paused leases", () => {
    expect(renderMcpControlBanner(null, "mac-922")).toBe("");

    const activeStatus: McpControlStatus = {
      vmId: "mac-922",
      active: true,
      clientId: "client-a",
      clientName: "Cursor",
      pausedByUser: false,
      manuallyPaused: false,
      pausedReason: null,
    };
    const activeHtml = renderMcpControlBanner(activeStatus, "mac-922");
    expect(activeHtml).toContain('role="status"');
    expect(activeHtml).toContain('aria-live="polite"');
    expect(activeHtml).toContain("Remote Control active");
    expect(activeHtml).toContain('data-action="mcp-pause-control"');
    expect(activeHtml).toContain('data-action="mcp-stop-control"');

    const pausedStatus: McpControlStatus = {
      ...activeStatus,
      pausedByUser: true,
      pausedReason: "User clicked inside Mac display",
    };
    const pausedHtml = renderMcpControlBanner(pausedStatus, "mac-922");
    expect(pausedHtml).toContain("Automation paused");
    expect(pausedHtml).toContain('data-action="mcp-resume-control"');
    expect(formatMcpControlStatusText(pausedStatus)).toContain("paused");

    // The user's pause outlives the client, so it must stay visible and resumable without one.
    const orphanedPause: McpControlStatus = {
      ...activeStatus,
      active: false,
      clientId: "",
      clientName: "",
      pausedByUser: true,
      manuallyPaused: true,
      pausedReason: "Automation paused by user",
    };
    const orphanedHtml = renderMcpControlBanner(orphanedPause, "mac-922");
    expect(orphanedHtml).toContain('data-action="mcp-resume-control"');
    expect(orphanedHtml).not.toContain('data-action="mcp-stop-control"');
    expect(formatMcpControlStatusText(orphanedPause)).toBe("Automation paused by user");
    expect(isMcpControlVisible(orphanedPause)).toBe(true);
    expect(isMcpControlVisible({ ...orphanedPause, manuallyPaused: false })).toBe(false);
  });

  it("renders App Settings pairing list, token redaction snippet, and audit log filters", () => {
    const snippet = buildMcpClientConfigSnippet("/Applications/SheepStation.app/Contents/MacOS/mcp-stdio-bridge");
    expect(snippet).toContain("mcp-stdio-bridge");
    expect(snippet).toContain("SHEEPSTATION_MCP_TOKEN");
    expect(snippet).toContain("<PASTE_TOKEN_ONCE>");
    expect(snippet).not.toContain("--token");
    expect(snippet).not.toContain("ssmcp_v1_");

    const ctx: AppSettingsContext = {
      unclassic: { status: null, pending: null, error: null },
      engine: { found: true, path: "/tmp/SheepShaver", detail: "Ready", source: "bundled", bundledAvailable: true },
      library: { path: "/tmp/Macs", exists: true },
      expertMode: false,
      quarantineDetected: false,
      stagedCache: { path: "/tmp/cache", exists: true, entries: 0, bytes: 0, inUse: 0 },
      clearingCache: false,
      mcp: {
        status: {
          enabled: true,
          listening: true,
          socketPath: "/tmp/mcp/mcp.sock",
          bridgeBinaryHint: "/Applications/SheepStation.app/Contents/MacOS/mcp-stdio-bridge",
        },
        clients: [
          {
            clientId: "cid-1",
            name: "Claude Desktop",
            tokenPrefix: "ssmcp_v1_ab12",
            createdAtUtc: "2026-12-22T12:00:00Z",
            lastUsedAtUtc: null,
            grants: [
              { vmId: "mac-922", vmName: "Mac OS 9.2.2", sessionOnly: false, capabilities: ["observe_ui"] },
              { vmId: "mac-922", vmName: "Mac OS 9.2.2", sessionOnly: true, capabilities: ["read_files", "run_scripts"] },
            ],
          },
        ],
        audit: [
          {
            seq: 1,
            timestampUtc: "2026-12-22T12:01:00Z",
            clientId: "cid-1",
            clientName: "Claude Desktop",
            vmId: "mac-922",
            vmName: "Mac OS 9.2.2",
            tool: "ui_snapshot",
            tier: "host-observed",
            capability: "observe_ui",
            argsSummary: "{}",
            outcome: "ok",
            reason: null,
            durationMs: 12,
          },
        ],
        filterClient: "",
        filterVm: "",
        vms: [{ id: "mac-922", name: "Mac OS 9.2.2" }],
      },
    };
    const html = renderAppSettings(ctx);
    expect(html).toContain("Automation (MCP)");
    expect(html).toContain("Listening");
    expect(html).toContain("Claude Desktop");
    expect(html).toContain("ssmcp_v1_ab12");
    expect(html).toContain('aria-label="Filter audit log by client"');
    expect(html).toContain('aria-label="Filter audit log by Mac"');
    expect(html).toContain("ui_snapshot");
    expect(html).toContain('aria-label="Revoke permission for Claude Desktop on Mac OS 9.2.2: Observe UI structure"');
    expect(html).toContain("<span>Mac OS 9.2.2: Observe UI structure</span>");
    // A session permission can be seen and withdrawn too.
    expect(html).toContain("<span>Mac OS 9.2.2: Read files in Mac OS 9 (until the Mac stops)</span>");
    expect(html).toContain("<span>Mac OS 9.2.2: Run AppleScript in Mac OS 9 (until the Mac stops)</span>");
    expect(html).toMatch(/data-action="mcp-revoke-grant"[^>]*data-capability="read_files"/);
    expect(html).toMatch(/data-action="mcp-revoke-grant"[^>]*data-capability="run_scripts"/);
    ctx.mcp!.clients[0].grants = [];
    expect(renderAppSettings(ctx)).toContain("No permissions");
  });

  it("preserves Remote Control window-title indicator across frontApp refreshes", () => {
    const vm = { name: "My Mac", os_version: "Mac OS 9.2.2" };
    expect(
      formatSdl3WindowTitle(vm, "Finder", true, { active: false, clientName: "", pausedByUser: true }),
    ).toBe("Mac OS 9.2.2 — My Mac — Finder [Remote Control Paused]");
    expect(formatSdl3WindowTitle(vm, "SimpleText", true, null)).toBe("Mac OS 9.2.2 — My Mac — SimpleText");
    expect(
      formatSdl3WindowTitle(vm, "SimpleText", true, {
        active: true,
        clientName: "Claude Desktop",
        pausedByUser: false,
      }),
    ).toBe("Mac OS 9.2.2 — My Mac — SimpleText [Remote Control: Claude Desktop]");
    expect(
      formatSdl3WindowTitle(vm, "Finder", true, {
        active: true,
        clientName: "Claude Desktop",
        pausedByUser: true,
      }),
    ).toBe("Mac OS 9.2.2 — My Mac — Finder [Remote Control Paused: Claude Desktop]");
  });

  it("returns null immediately when consent prompt is already aborted/expired", async () => {
    const controller = new AbortController();
    controller.abort();
    const prompt: PendingConsentPrompt = {
      requestId: "expired-1",
      clientId: "client-a",
      clientName: "Claude Desktop",
      vmId: "mac-922",
      vmName: "Mac OS 9.2.2",
      capability: "observe_ui",
      capabilityLabel: "Observe UI structure",
      title: "Expired prompt",
      body: "Already expired",
      createdAtMs: 0,
      sessionOnly: false,
    };
    await expect(promptUserForConsent(prompt, controller.signal)).resolves.toBeNull();
  });
});

describe("Mac Settings opened during a pause", () => {
  it("loads control statuses, after listening for changes, before its first render", () => {
    const branch = mainTs.slice(mainTs.indexOf('if (params.get("settings")) {'));
    const firstRender = branch.indexOf("\n    render();");
    const load = branch.indexOf("\n    await refreshMcpControlStatuses();");
    const listening = branch.indexOf('listen("mcp-control-changed"');
    expect(listening).toBeGreaterThan(-1);
    expect(load).toBeGreaterThan(listening);
    expect(firstRender).toBeGreaterThan(load);
  });
});
