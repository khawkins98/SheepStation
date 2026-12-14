import { beforeAll, describe, expect, it, vi } from "vitest";
import mainTs from "../main.ts?raw";
import {
  GUEST_TOOLS_CHECKING,
  GUEST_TOOLS_NOT_RUNNING,
  GUEST_TOOLS_TRAY_FULL,
  GUEST_TOOLS_UPDATE_LABEL,
  guestToolsInstallSummary,
  guestToolsInsertedMessage,
  guestToolsNotes,
  guestToolsReadiness,
  guestToolsUpdateCue,
  shouldPromptGuestTools,
  type GuestToolsStatus,
} from "./guest-tools.ts";
import { deviceMenuItems, renderDeviceMenuHtml } from "./device-menus.ts";
import { renderGuestToolsGroup } from "../settings/sections.ts";
import type { VmProfile } from "./ipc-types.ts";

function mac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "test.sheepvm",
    name: "Test Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: [],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    storage_topology: "native-separate-v1",
    newworld_boot_role: "installed",
    ...over,
  } as VmProfile;
}

function status(applies: boolean | null = true, over: Partial<GuestToolsStatus> = {}): GuestToolsStatus {
  return {
    available: true,
    unavailableReason: null,
    volumeName: "SheepStation Guest Tools",
    discVersion: 1,
    updateAvailable: false,
    seenDiscVersion: null,
    updatedComponents: [],
    holdingOlderDisc: false,
    components: [
      {
        id: "secure-web-certificate",
        name: "Secure Web Certificate",
        version: 1,
        description: "Installs the certificate.",
        folder: "Secure Web Certificate",
        instructions: 'Open the folder and double-click "Install Certificate".',
        guideUrl: "http://10.0.2.2:4430/",
        applies,
        note: applies === false ? "SheepSSL is off for this Mac." : null,
      },
      {
        id: "dummy",
        name: "Dummy Tool",
        version: 3,
        description: "A second component with no check.",
        folder: "Dummy Tool",
        instructions: null,
        guideUrl: null,
        applies: null,
        note: null,
      },
    ],
    ...over,
  };
}

describe("Insert Guest Tools readiness", () => {
  it("is enabled only while the Mac runs with an empty drive", () => {
    expect(guestToolsReadiness(mac(), true, status())).toEqual({ enabled: true, reason: null });
  });

  it("refuses a stopped Mac: never a startup disc", () => {
    expect(guestToolsReadiness(mac(), false, status())).toEqual({ enabled: false, reason: GUEST_TOOLS_NOT_RUNNING });
  });

  it("refuses a full tray and never ejects on its own", () => {
    const vm = mac({ runtime_optical_media: "/tmp/other.iso" });
    expect(guestToolsReadiness(vm, true, status())).toEqual({ enabled: false, reason: GUEST_TOOLS_TRAY_FULL });
  });

  it("is not SheepSSL-gated: a component that does not apply still lets the disc go in", () => {
    expect(guestToolsReadiness(mac(), true, status(false)).enabled).toBe(true);
  });

  it("says why when the drive itself cannot take a disc, or the build has no disc", () => {
    const removable = guestToolsReadiness(mac({ exchange_disk: "/tmp/x.dsk" }), true, status());
    expect(removable.enabled).toBe(false);
    expect(removable.reason).toContain("removable disk");
    expect(guestToolsReadiness(mac(), true, undefined)).toEqual({ enabled: false, reason: GUEST_TOOLS_CHECKING });
    const missing = guestToolsReadiness(mac(), true, status(true, { available: false, unavailableReason: "No disc in this build." }));
    expect(missing).toEqual({ enabled: false, reason: "No disc in this build." });
  });
});

describe("shouldPromptGuestTools", () => {
  it("returns true for an unseen, running, installed Mac with an empty drive", () => {
    expect(shouldPromptGuestTools(mac(), true, status(), false)).toBe(true);
  });

  it("returns false when Guest Tools was already inserted before", () => {
    expect(shouldPromptGuestTools(mac(), true, status(true, { seenDiscVersion: 1 }), false)).toBe(false);
  });

  it("returns false when the user dismissed the prompt for this Mac", () => {
    expect(shouldPromptGuestTools(mac({ guest_tools_prompt_dismissed: true }), true, status(), false)).toBe(false);
  });

  it("returns false when already prompted in this session", () => {
    expect(shouldPromptGuestTools(mac(), true, status(), true)).toBe(false);
  });

  it("returns false when the Mac is stopped, tray is full, bundle is missing, or status is pending", () => {
    expect(shouldPromptGuestTools(mac(), false, status(), false)).toBe(false);
    expect(shouldPromptGuestTools(mac({ runtime_optical_media: "/tmp/other.iso" }), true, status(), false)).toBe(false);
    expect(shouldPromptGuestTools(mac(), true, status(true, { available: false }), false)).toBe(false);
    expect(shouldPromptGuestTools(mac(), true, null, false)).toBe(false);
    expect(shouldPromptGuestTools(mac(), true, undefined, false)).toBe(false);
    expect(shouldPromptGuestTools(mac({ newworld_boot_role: "installer" }), true, status(), false)).toBe(false);
    expect(shouldPromptGuestTools(mac({ exchange_disk: "/tmp/x.dsk" }), true, status(), false)).toBe(false);
  });
});

describe("Guest Tools notes come from the manifest", () => {
  it("gives each component its instructions, guide page and not-applicable note", () => {
    const notes = guestToolsNotes(status(false));
    expect(notes.map((n) => n.component)).toEqual(["Secure Web Certificate", "Dummy Tool"]);
    expect(notes[0].text).toContain("Install Certificate");
    expect(notes[0].text).toContain("SheepSSL is off for this Mac.");
    expect(notes[0].notApplicable).toBe(true);
    expect(notes[0].guideUrl).toBe("http://10.0.2.2:4430/");
    expect(notes[1].text).toBe("A second component with no check.");
    expect(guestToolsNotes(status(true))[0].text).not.toContain("off");
  });
});

describe("Guest Tools surfaces", () => {
  beforeAll(() => {
    // The shared escaper delegates to a text node; the same stub the menu and settings suites use.
    vi.stubGlobal("document", {
      createElement: () => {
        let text = "";
        return {
          set textContent(value: string) { text = value; },
          get innerHTML() {
            return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;")
              .replaceAll('"', "&quot;");
          },
        };
      },
    });
  });
  const view = { running: true, hasWorkDisk: false, workDiskOnTheMac: false, writableVolumesSupported: true };

  it("Optical Drive menu: enabled with readiness, disabled with its reason as the tooltip", () => {
    const on = deviceMenuItems("optical", mac(), { ...view, guestTools: { enabled: true, reason: null } });
    expect(on.find((i) => i.action === "insert-guest-tools")?.enabled).toBe(true);
    const stopped = deviceMenuItems("optical", mac(), { ...view, running: false,
      guestTools: guestToolsReadiness(mac(), false, status()) });
    const item = stopped.find((i) => i.action === "insert-guest-tools")!;
    expect(item.enabled).toBe(false);
    expect(item.hint).toBe(GUEST_TOOLS_NOT_RUNNING);
    expect(renderDeviceMenuHtml([item], null, "x")).toContain(`title="${GUEST_TOOLS_NOT_RUNNING}"`);
    // Not checked yet: shown, disabled.
    expect(deviceMenuItems("optical", mac(), view).find((i) => i.action === "insert-guest-tools")?.enabled).toBe(false);
  });

  it("CD/DVD settings group: button, reason, per-component notes and the guide address", () => {
    const running = renderGuestToolsGroup(mac(), true, status(false));
    expect(running).toContain('data-action="insert-guest-tools"');
    expect(running).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(running).toContain("<code>http://10.0.2.2:4430/</code>");
    expect(running).toContain("SheepSSL is off for this Mac.");
    expect(running).toContain("Dummy Tool");
    const applicable = renderGuestToolsGroup(mac(), true, status(true));
    expect(applicable).not.toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(applicable).not.toContain("SheepSSL is off for this Mac.");
    expect(applicable).toContain("Install Certificate");
    const full = renderGuestToolsGroup(mac({ runtime_optical_media: "/tmp/a.iso" }), true, status());
    expect(full).toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(full).toContain(GUEST_TOOLS_TRAY_FULL);
    expect(applicable).not.toContain('id="guest-tools-update"');
  });

  it("shows a non-intrusive update cue in Settings and Optical Drive menu when updateAvailable is true", () => {
    const updatedStatus = status(true, {
      discVersion: 2,
      updateAvailable: true,
      seenDiscVersion: 1,
      updatedComponents: ["dummy"],
      holdingOlderDisc: false,
    });
    const cue = guestToolsUpdateCue(updatedStatus);
    expect(cue).toContain("disc v2");
    expect(cue).toContain("last inserted v1");
    expect(cue).toContain("Dummy Tool");

    const html = renderGuestToolsGroup(mac(), true, updatedStatus);
    expect(html).toContain('id="guest-tools-update"');
    expect(html).toContain("Update available:");
    expect(html).toContain("Dummy Tool");

    const discBumpOnly = guestToolsUpdateCue(status(true, {
      discVersion: 2,
      updateAvailable: true,
      seenDiscVersion: 1,
      updatedComponents: [],
      holdingOlderDisc: true,
    }));
    expect(discBumpOnly).toContain("disc v2");
    expect(discBumpOnly).toContain("older Guest Tools disc is in the drive");

    const menuItems = deviceMenuItems("optical", mac(), {
      ...view,
      guestTools: { enabled: true, reason: null, updateAvailable: true },
    });
    const menuItem = menuItems.find((i) => i.action === "insert-guest-tools");
    expect(menuItem?.label).toBe(GUEST_TOOLS_UPDATE_LABEL);
    expect(menuItem?.enabled).toBe(true);
  });

  it("hides holdingOlderDisc when updateAvailable is false or the bundle is unavailable", () => {
    const notUpdating = status(true, {
      discVersion: 2,
      updateAvailable: false,
      seenDiscVersion: null,
      updatedComponents: ["dummy"],
      holdingOlderDisc: true,
    });
    expect(guestToolsUpdateCue(notUpdating)).toBeNull();
    const html = renderGuestToolsGroup(mac(), true, notUpdating);
    expect(html).not.toContain('id="guest-tools-update"');
    expect(html).not.toContain("older Guest Tools disc");

    const unavailable = status(true, {
      available: false,
      unavailableReason: "No disc in this build.",
      updateAvailable: true,
      holdingOlderDisc: true,
    });
    expect(guestToolsUpdateCue(unavailable)).toBeNull();
  });

  it("points the insert toast to Setup Guest Tools and warms Guest Tools status in main.ts", () => {
    const toast = guestToolsInsertedMessage(status());
    expect(toast).toContain("SheepStation Guest Tools");
    expect(toast).toContain('"Setup Guest Tools"');
    expect(toast).not.toContain("Install Certificate");
    expect(guestToolsInsertedMessage(null)).toContain('"Setup Guest Tools"');

    expect(mainTs).toContain("guestToolsInsertedMessage(status)");
    expect(mainTs).not.toContain("const first = guestToolsNotes(status)[0]");

    const libraryVmUpdatedStart = mainTs.indexOf('listen("vm-updated",');
    expect(libraryVmUpdatedStart).toBeGreaterThanOrEqual(0);
    const libraryVmUpdatedEnd = mainTs.indexOf('listen("vm-samepid-restarted",', libraryVmUpdatedStart);
    expect(libraryVmUpdatedEnd).toBeGreaterThan(libraryVmUpdatedStart);

    const settingsVmUpdatedStart = mainTs.indexOf('registerSettingsUnlisten(listen("vm-updated"');
    const settingsVmUpdated = mainTs.slice(
      settingsVmUpdatedStart,
      mainTs.indexOf('registerSettingsUnlisten(listen("vm-samepid-restarted"', settingsVmUpdatedStart),
    );
    expect(settingsVmUpdated).toContain("reloadGuestToolsStatus(settingsVmId");
  });

  it("distinguishes reported Guest Tools installation (disc/cert/tz) from disc-seen-only", () => {
    expect(guestToolsInstallSummary(null)).toBeNull();
    expect(guestToolsInstallSummary(status(true, { available: false }))).toBeNull();

    const unseen = guestToolsInstallSummary(status());
    expect(unseen?.kind).toBe("unseen");
    expect(unseen?.text).toContain("Not installed yet");

    const seenOnly = guestToolsInstallSummary(status(true, { seenDiscVersion: 7 }));
    expect(seenOnly?.kind).toBe("disc-seen");
    expect(seenOnly?.text).toContain("Disc v7 inserted only");

    const installed = guestToolsInstallSummary(status(true, {
      discVersion: 7,
      seenDiscVersion: 7,
      installedDiscVersion: 7,
      certInstalled: true,
      tzInstalled: false,
    }));
    expect(installed?.kind).toBe("installed");
    expect(installed?.text).toContain("v7");
    expect(installed?.text).toContain("CA cert: installed");
    expect(installed?.text).toContain("Time zone: not reported");

    const html = renderGuestToolsGroup(mac(), true, status(true, {
      discVersion: 7,
      seenDiscVersion: 7,
      installedDiscVersion: 7,
      certInstalled: true,
      tzInstalled: true,
    }));
    expect(html).toContain('id="guest-tools-install-status"');
    expect(html).toContain('data-guest-tools-install-status="installed"');
    expect(html).toContain("Time zone: synced");

    expect(shouldPromptGuestTools(mac(), true, status(true, {
      seenDiscVersion: null,
      installedDiscVersion: 7,
    }), false)).toBe(false);
    expect(shouldPromptGuestTools(mac(), true, status(true, {
      seenDiscVersion: null,
      certInstalled: true,
    }), false)).toBe(false);
  });
});
