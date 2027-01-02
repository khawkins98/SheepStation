import { beforeAll, describe, expect, it, vi } from "vitest";
import mainTs from "../main.ts?raw";
import libraryActionsTs from "../library/library-actions.ts?raw";
import mediaModalsTs from "../library/media-modals.ts?raw";
import uiHelpersTs from "../state/ui-helpers.ts?raw";
import {
  GUEST_TOOLS_CHECKING,
  GUEST_TOOLS_LABEL,
  GUEST_TOOLS_NOT_RUNNING,
  GUEST_TOOLS_TRAY_FULL,
  GUEST_TOOLS_UNCLASSIC_SLOT_BUSY,
  GUEST_TOOLS_UPDATE_LABEL,
  SHEEPSTATION_DISC_ALREADY_ATTACHED,
  guestToolsInstallSummary,
  guestToolsInsertedMessage,
  guestToolsNotes,
  guestToolsReadiness,
  guestToolsUpdateCue,
  shouldPromptGuestTools,
  GuestToolsAfterInstall,
  offerGuestToolsAtFinish,
  offerUpdatesAtFinish,
  setupDiscChoices,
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

describe("Insert SheepStation Disc readiness", () => {
  it("is enabled when the Mac runs with an empty drive or via .Disk fallback when slot 1 is occupied", () => {
    expect(guestToolsReadiness(mac(), true, status())).toEqual({ enabled: true, reason: null });
    expect(guestToolsReadiness(mac({ runtime_optical_media: "/tmp/other.iso" }), true, status())).toEqual({ enabled: true, reason: null });
    expect(guestToolsReadiness(mac({ exchange_disk: "/tmp/x.dsk" }), true, status())).toEqual({ enabled: true, reason: null });
    expect(guestToolsReadiness(mac(), true, status(), false, true)).toEqual({ enabled: true, reason: null });
  });

  it("refuses a stopped Mac: never a startup disc", () => {
    expect(guestToolsReadiness(mac(), false, status())).toEqual({ enabled: false, reason: GUEST_TOOLS_NOT_RUNNING });
  });

  it("refuses double-attach when already attached in .Disk or ATAPI, and excludes New Classic", () => {
    expect(guestToolsReadiness(mac(), true, status(), true)).toEqual({
      enabled: false,
      reason: SHEEPSTATION_DISC_ALREADY_ATTACHED,
    });
    expect(
      guestToolsReadiness(
        mac({ runtime_optical_media: "/tmp/guest-tools/sheepstation-guest-tools-17.img" }),
        true,
        status(),
      ),
    ).toEqual({
      enabled: false,
      reason: SHEEPSTATION_DISC_ALREADY_ATTACHED,
    });
    expect(
      guestToolsReadiness(mac({ system_architecture: "newclassic" }), true, status()).enabled,
    ).toBe(false);
    expect(GUEST_TOOLS_TRAY_FULL).toBeTruthy();
    expect(GUEST_TOOLS_UNCLASSIC_SLOT_BUSY).toBeTruthy();
    expect(GUEST_TOOLS_LABEL).toBe("Insert SheepStation Disc");
  });

  it("is not SheepSSL-gated: a component that does not apply still lets the disc go in", () => {
    expect(guestToolsReadiness(mac(), true, status(false)).enabled).toBe(true);
  });

  it("says why when the drive itself cannot take a disc, or the build has no disc", () => {
    const oldworld = guestToolsReadiness(mac({ machine_target: "oldworld" }), true, status());
    expect(oldworld.enabled).toBe(false);
    expect(guestToolsReadiness(mac(), true, undefined)).toEqual({ enabled: false, reason: GUEST_TOOLS_CHECKING });
    const missing = guestToolsReadiness(mac(), true, status(true, { available: false, unavailableReason: "No disc in this build." }));
    expect(missing).toEqual({ enabled: false, reason: "No disc in this build." });
  });
});

describe("Guest Tools at installer ejection", () => {
  const fresh = mac({ newworld_boot_role: "installer" });
  it("only offers a first insertion with a usable bundle on a native installer", () => {
    expect(offerGuestToolsAtFinish(fresh, status())).toBe(true);
    for (const blocked of [
      mac(), mac({ newworld_boot_role: "target-pending" }), mac({ newworld_boot_role: "target-failed" }),
      { ...fresh, machine_target: "oldworld" }, { ...fresh, exchange_disk: "/busy" },
      { ...fresh, runtime_optical_media: "/busy" }, { ...fresh, guest_tools_prompt_dismissed: true },
      { ...fresh, system_disk_import: {} }, { ...fresh, guest_tools_seen: { disc_version: 1, components: {} } },
    ]) expect(offerGuestToolsAtFinish(blocked as VmProfile, status())).toBe(false);
    for (const unavailable of [null, undefined, status(true, { available: false }),
      status(true, { installedDiscVersion: 1 }), status(true, { certInstalled: true }),
      status(true, { seenDiscVersion: 1 })]) {
      expect(offerGuestToolsAtFinish(fresh, unavailable)).toBe(false);
    }
  });

  it("offers local updates independently of the bundled disc and defaults to stock", () => {
    expect(offerUpdatesAtFinish(fresh, null)).toBe(true);
    for (const blocked of [mac(), { ...fresh, os_target: "macos921" }, { ...fresh, exchange_disk: "/busy" },
      { ...fresh, system_disk_import: {} }, { ...fresh, guest_tools_prompt_dismissed: true }]) {
      expect(offerUpdatesAtFinish(blocked as VmProfile, status())).toBe(false);
    }
    expect(setupDiscChoices(false, false, 0)).toBe("");
    expect(setupDiscChoices(false, true, 0)).not.toContain("tools-after-install");
    expect(setupDiscChoices(true, false, 9)).not.toContain("updates-after-install");
    const html = setupDiscChoices(true, true, 9);
    expect(html.match(/name="setup-disc"/g)).toHaveLength(3);
    expect(html).toContain('value="tools"');
    expect(html).toContain('value="runtime"');
    expect(html).toContain("English Mac OS 9.2.2 only");
    expect(setupDiscChoices(true, false, 9)).not.toContain("runtime-after-install");
    expect(html.match(/ checked/g)).toHaveLength(1);
    expect(html).toContain('value="skip" checked');
    expect(html).toContain("Insert SheepStation Disc");
  });

  it.each(["updates", "runtime"] as const)("only requests the %s picker once for the selected run", (disc) => {
    vi.useFakeTimers();
    try {
      const queue = new GuestToolsAfterInstall();
      const ready = vi.fn();
      queue.arm("mac", 10, disc);
      for (const run of [9, 10, 10]) queue.confirmed("mac", run, () => false, ready, vi.fn());
      vi.advanceTimersByTime(3000);
      expect(ready).toHaveBeenCalledExactlyOnceWith(10, disc);
    } finally { vi.useRealTimers(); }
  });

  it("offers Finder eject before forcing a Guest Services disc out", () => {
    const prompt = mediaModalsTs.slice(
      mediaModalsTs.indexOf("export function confirmForceEject"),
      mediaModalsTs.indexOf("export async function changeSoftwareDisc"),
    );
    expect(prompt).toContain("Command-Y");
    expect(prompt).toContain('cancelLabel: "Keep Disc"');
    expect(prompt).toContain("destructive: true");
    const change = mediaModalsTs.slice(
      mediaModalsTs.indexOf("export async function changeSoftwareDisc"),
      mediaModalsTs.indexOf('invoke<void>("guest_depot"'),
    );
    expect(change).toContain("if (!insert && !await confirmForceEject()) return;");
  });

  it("asks about English 9.2.2 before picking runtime media and respects cancellation", () => {
    const change = mediaModalsTs.slice(
      mediaModalsTs.indexOf("export async function changeSoftwareDisc"),
      mediaModalsTs.indexOf("export function reportStagedRenames"),
    );
    const question = change.indexOf('insert && kind === "runtime" && !await askConfirm');
    const picker = change.indexOf("await openDialog");
    const insert = change.indexOf('invoke<void>("guest_depot"');
    expect(insert).toBeGreaterThan(picker);
    expect(change.slice(insert)).toContain("if (store.storageBusy) {");
    expect(change.slice(insert)).toContain("if (expectedRunId === undefined) return;");
    expect(change.slice(insert)).toMatch(/await withStorageBusy\(\s*id,\s*updateSource/);
    expect(question).toBeGreaterThan(0);
    expect(change.slice(question, picker)).toContain("English Mac OS 9.2.2");
    expect(change.slice(question, picker)).toContain("})) return;");
    expect(change.slice(picker, insert)).toContain('if (insert && !updateSource && typeof source !== "string") return;');
    expect(change.slice(insert)).toContain("kind, token, source, expectedRunId, updateSource");
  });

  it("selects the verified channel only for a configured first-run apps request", () => {
    const change = mediaModalsTs.slice(
      mediaModalsTs.indexOf("export async function changeSoftwareDisc"),
      mediaModalsTs.indexOf("export function reportStagedRenames"),
    );
    const session = change.indexOf('if (!token)');
    const download = change.indexOf('if (insert && kind === "updates" && expectedRunId !== undefined && session.private_updates)');
    const picker = change.indexOf('insert && !updateSource ? await openDialog');
    expect(session).toBeGreaterThan(0);
    expect(download).toBeGreaterThan(session);
    expect(picker).toBeGreaterThan(download);
    expect(change.slice(download, picker)).toContain('updateSource = "download"');
    expect(change).toContain('kind, token, source, expectedRunId, updateSource');
    expect(change).toContain("Wait for the current storage operation to finish.");
    expect(change).toContain('insert a verified cached copy, or choose a local disc');
  });

  it("counts a confirmed setup offer once for this Mac even when skipped", () => {
    const finish = libraryActionsTs.slice(
      libraryActionsTs.indexOf("const offer = vm && offerGuestToolsAtFinish"),
      libraryActionsTs.indexOf('case "boot-installer-again":'),
    );
    const mark = finish.indexOf('await invoke("mark_vm_installed", { id })');
    const remember = finish.indexOf("if (offer || updates) store.guestToolsPromptedThisSession.add(id)");
    const start = finish.indexOf("await startMac(id, insertAfterInstall)");
    expect(finish.indexOf("if (!confirmed) return true;")).toBeGreaterThan(0);
    expect(mark).toBeGreaterThan(finish.indexOf("if (!confirmed) return true;"));
    expect(remember).toBeGreaterThan(mark);
    expect(remember).toBeLessThan(start);
    expect(finish.slice(0, mark)).not.toContain("guestToolsPromptedThisSession.add");
  });

  it("defers UnClassic disk attachment on setup-disc first boot", () => {
    const startFn = libraryActionsTs.slice(
      libraryActionsTs.indexOf("export async function startMac(id: string, insertAfterInstall?: SetupDisc)"),
      libraryActionsTs.indexOf("export function updateLibraryAdmissionCountdown("),
    );
    expect(startFn).toContain("skipUnclassicDisk: Boolean(insertAfterInstall)");
    expect(startFn).toMatch(/!insertAfterInstall\s*&&\s*selected\?\.unclassic\?\.enabled/);
  });

  it("waits for Finder and a busy host, then inserts only once for the confirmed run", () => {
    vi.useFakeTimers();
    try {
      const queue = new GuestToolsAfterInstall();
      const ready = vi.fn(), expired = vi.fn();
      let busy = true;
      queue.arm("mac", 42);
      queue.confirmed("another", 42, () => false, ready, expired);
      queue.confirmed("mac", 41, () => false, ready, expired);
      queue.confirmed("mac", 42, () => busy, ready, expired);
      queue.confirmed("mac", 42, () => false, ready, expired);
      vi.advanceTimersByTime(4500);
      expect(ready).not.toHaveBeenCalled();
      expect(queue.pending("mac")).toBe(true);
      busy = false;
      vi.advanceTimersByTime(500);
      expect(ready).toHaveBeenCalledExactlyOnceWith(42, "tools");
      expect(queue.pending("mac")).toBe(false);
      expect(expired).not.toHaveBeenCalled();
    } finally { vi.useRealTimers(); }
  });

  it("cancels on stop or a new launch and expires a blocked request", () => {
    vi.useFakeTimers();
    try {
      const queue = new GuestToolsAfterInstall();
      const ready = vi.fn(), expired = vi.fn();
      queue.arm("mac", 1);
      queue.confirmed("mac", 1, () => false, ready, expired);
      vi.advanceTimersByTime(2999);
      expect(ready).not.toHaveBeenCalled();
      queue.clear("mac");
      queue.arm("mac", 2);
      queue.confirmed("mac", 2, () => false, ready, expired);
      queue.arm("mac", 3);
      queue.confirmed("mac", 3, () => true, ready, expired);
      vi.advanceTimersByTime(30_000);
      expect(queue.pending("mac")).toBe(false);
      expect(ready).not.toHaveBeenCalled();
      expect(expired).toHaveBeenCalledTimes(1);
    } finally { vi.useRealTimers(); }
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
    expect(shouldPromptGuestTools(mac(), true, status(true, { unclassicDiskAttached: true }), false)).toBe(false);
  });

  it("keeps readiness enabled even when UnClassic holds device 1 while auto-prompt stays off", () => {
    const readiness = guestToolsReadiness(mac(), true, status(true, { unclassicDiskAttached: true }), false, true);
    expect(readiness).toEqual({ enabled: true, reason: null });
  });
});

describe("Guest Tools notes come from the manifest", () => {
  it("shows Hosted OpenGL prerequisites without suggesting an unsupported guest install", () => {
    const hosted = {
      ...status(true).components[0],
      id: "hosted-opengl",
      name: "Hosted OpenGL Preview",
      instructions: "Run Install Hosted OpenGL.",
      guideUrl: null,
      applies: false,
      note: "Choose Use Boot Media ROM first.",
    };
    expect(guestToolsNotes(status(true, { components: [hosted] }))[0]).toMatchObject({
      text: "Choose Use Boot Media ROM first.",
      notApplicable: true,
    });
    expect(guestToolsNotes(status(true, { components: [{ ...hosted, applies: true }] }))[0].text)
      .toBe("Run Install Hosted OpenGL.");
  });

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
    const full = renderGuestToolsGroup(mac({ runtime_optical_media: "/tmp/guest-tools/sheepstation-guest-tools-2.img" }), true, status());
    expect(full).toMatch(/data-action="insert-guest-tools"[^>]*disabled/);
    expect(full).toContain(SHEEPSTATION_DISC_ALREADY_ATTACHED);
    const detached = renderGuestToolsGroup(mac(), true, status(), true);
    expect(detached).toContain('data-action="detach-transient-sheepstation-disc"');
    expect(detached).toContain("Detach SheepStation Disc");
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
    expect(discBumpOnly).toContain("older SheepStation Disc is in the drive");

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

  it("points the insert toast to SheepStation Setup and warms Guest Tools status in main.ts", () => {
    const toast = guestToolsInsertedMessage(status());
    expect(toast).toContain("SheepStation Guest Tools");
    expect(toast).toContain('"SheepStation Setup"');
    expect(toast).not.toContain("Install Certificate");
    expect(guestToolsInsertedMessage(null)).toContain('"SheepStation Setup"');

    expect(mediaModalsTs).toContain("guestToolsInsertedMessage(status)");
    expect(mediaModalsTs).not.toContain("const first = guestToolsNotes(status)[0]");
    expect(uiHelpersTs).toContain("saveDiscTitle");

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
  it("does not auto-prompt during setup after target confirmation", () => {
    expect(shouldPromptGuestTools(mac({ os93_setup: "checking", newworld_boot_role: "installed" }), true, status(), false)).toBe(false);
  });

});
