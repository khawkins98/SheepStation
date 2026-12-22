import { beforeAll, describe, expect, it, vi } from "vitest";
import type { SystemArchitecturePolicyDto, VmProfile } from "../shared/ipc-types.ts";
import { renderSettingsSectionContent, type SettingsRenderContext } from "./sections.ts";
import {
  NEW_CLASSIC_DELETE_CONFIRM,
  NEW_CLASSIC_REVERT_CONFIRM,
  NEW_CLASSIC_WARNING,
  SYSTEM_ARCHITECTURE_CHOICES,
  currentSystemArchitecture,
  newClassicSnapshotState,
  renderSystemArchitectureGroup,
  resolveSystemArchitectureChange,
} from "./system-architecture.ts";

/**
 * Settings → Advanced → System architecture (#2871). What must hold: an existing Mac with no
 * setting shows Coherent Memory; New Classic is offered only to a Mac that can run it and asks
 * before saving; the control is a real radio group that locks while the Mac runs.
 */
beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;");
        },
      };
    },
  });
});

const context: SettingsRenderContext = {
  developerTools: false,
  mediaCheck: null,
  backups: new Map(),
  debugEnvVars: () => ({}),
  discLabelFor: (path) => path,
  writableVolumes: null,
};

function installed(extra: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "test.sheepvm", name: "Test Mac", rom_path: "", ram_mb: 256, disk_paths: [], cd_path: "",
    screen: "win/800/600", machine_target: "newworld", ati_graphics: true,
    storage_topology: "native-separate-v1", system_disk: "/managed/system.dsk",
    newworld_boot_role: "installed",
    ...extra,
  };
}


describe("currentSystemArchitecture", () => {
  it("reads an absent, null, legacy routed, or unknown value as Coherent Memory, the default", () => {
    expect(currentSystemArchitecture(installed())).toBe("coherent");
    expect(currentSystemArchitecture(installed({ system_architecture: null }))).toBe("coherent");
    expect(currentSystemArchitecture(installed({ system_architecture: "bogus" as never }))).toBe("coherent");
    expect(currentSystemArchitecture(installed({ system_architecture: "routed" as never }))).toBe("coherent");
    expect(currentSystemArchitecture(installed({ system_architecture: "newclassic" }))).toBe("newclassic");
    expect(currentSystemArchitecture(installed({ machine_target: "oldworld", system_architecture: "newclassic" }))).toBe("coherent");
  });
});

function makeArchPolicy(overrides: Partial<SystemArchitecturePolicyDto> = {}): SystemArchitecturePolicyDto {
  return {
    visible: true,
    effective: "coherent",
    choices: SYSTEM_ARCHITECTURE_CHOICES.map((c) => ({
      value: c.value,
      title: c.title,
      badge: c.badge,
      optionLabel: c.option,
      description: c.description,
      available: true,
      disabledReason: null,
    })),
    newclassicUnavailableReason: null,
    requires256MbForChange: false,
    snapshot: { visible: false, canRevert: false, canDelete: false, takenAt: null },
    ...overrides,
  };
}

describe("resolveSystemArchitectureChange", () => {
  it("asks before New Classic and saves only on an explicit yes", async () => {
    const yes = vi.fn(async () => true);
    const no = vi.fn(async () => false);
    expect(await resolveSystemArchitectureChange("coherent", "newclassic", yes)).toBe("newclassic");
    expect(await resolveSystemArchitectureChange("coherent", "newclassic", no)).toBeNull();
    expect(yes).toHaveBeenCalledTimes(1);
  });

  it("switches back to Coherent without asking, and ignores no-ops", async () => {
    const ask = vi.fn(async () => true);
    expect(await resolveSystemArchitectureChange("newclassic", "coherent", ask)).toBe("coherent");
    expect(await resolveSystemArchitectureChange("coherent", "coherent", ask)).toBeNull();
    expect(ask).not.toHaveBeenCalled();
  });
});

describe("renderSystemArchitectureGroup", () => {
  const selected = (html: string) => [...html.matchAll(/<option value="([a-z]+)"\s+selected/g)].map((m) => m[1]);

  it("offers two labelled choices (Coherent and New Classic) and explains each in plain words", () => {
    const html = renderSystemArchitectureGroup(installed(), false, makeArchPolicy());
    expect(html).toContain('<label for="setting-system-architecture">');
    expect(html).toContain('aria-describedby="system-architecture-choices"');
    expect(SYSTEM_ARCHITECTURE_CHOICES.map((c) => c.value)).toEqual(["coherent", "newclassic"]);
    for (const choice of SYSTEM_ARCHITECTURE_CHOICES) {
      expect(html).toContain(`<option value="${choice.value}"`);
      expect(html).toContain(`<dt>${choice.title}`);
      expect(html).toContain(choice.description.slice(0, 40));
    }
    expect(html).toContain(">Coherent Memory (default)</option>");
    expect(html).toContain("Default · recommended");
    expect(html).toContain(">New Classic (experimental)</option>");
    expect(html).not.toContain("routed");
    expect(selected(html)).toEqual(["coherent"]);
    expect(html).not.toContain("aria-pressed");
    const coherentDesc = SYSTEM_ARCHITECTURE_CHOICES.find((c) => c.value === "coherent")!.description;
    expect(coherentDesc).toContain("Virtual Memory (128, 256, 512 or 768 MB");
  });

  it("names New Classic's known gaps, that changes persist, and the snapshot", () => {
    const description = SYSTEM_ARCHITECTURE_CHOICES.find((c) => c.value === "newclassic")!.description;
    for (const gap of ["ATI 3D", "USB", "CD drive", "virtual memory", "first partition",
      "shared folder", "networking", "VDE/AppleTalk", "Photoshop 7.0.1", "clock",
      "are kept", "snapshot", "before the last New Classic session"]) {
      expect(description).toContain(gap);
    }
    // #2851/#3728/#3747/#3767: pointer, AltiVec VR save/restore, ExtFS, and CLI slirp Ethernet
    // landed, so the copy must not claim the mouse does not move or list those as wholly absent.
    expect(description).not.toContain("mouse does not move");
    expect(description).not.toContain("no ATI 3D acceleration, networking, USB, shared folder");
    expect(description).not.toContain("AltiVec-heavy applications may crash");
    expect(NEW_CLASSIC_WARNING.body).not.toContain("mouse");
    expect(description).not.toContain("not kept");
    expect(description).not.toContain("temporary copy");
    for (const words of ["real disk", "changes are kept", "snapshot", "LAST New Classic session", "revert"]) {
      expect(NEW_CLASSIC_WARNING.body).toContain(words);
    }
  });

  it("disables New Classic with the reason for a Mac that cannot run it", () => {
    const policy = makeArchPolicy({
      choices: SYSTEM_ARCHITECTURE_CHOICES.map((c) => ({
        value: c.value,
        title: c.title,
        badge: c.badge,
        optionLabel: c.option,
        description: c.description,
        available: c.value !== "newclassic",
        disabledReason: c.value === "newclassic" ? "Finish installing Mac OS 9.2.2 first." : null,
      })),
      newclassicUnavailableReason: "Finish installing Mac OS 9.2.2 first.",
    });
    const html = renderSystemArchitectureGroup(installed({ newworld_boot_role: "installer" }), false, policy);
    expect(html).toMatch(/<option value="newclassic"\s+disabled>/);
    expect(html).toContain('aria-describedby="system-architecture-choices system-architecture-newclassic-reason"');
    expect(html).toContain("New Classic is not available for this Mac: Finish installing");
  });

  it("keeps a saved New Classic choice selectable so it can be switched back", () => {
    const policy = makeArchPolicy({
      effective: "newclassic",
      newclassicUnavailableReason: null,
    });
    const html = renderSystemArchitectureGroup(installed({ system_architecture: "newclassic", guest_virtual_memory: true }), false, policy);
    expect(selected(html)).toEqual(["newclassic"]);
    expect(html).not.toContain("not available for this Mac");
  });

  it("renders backend-gated 256 MB prompt when requires256MbForChange=true", () => {
    const restrictedPolicy = makeArchPolicy({
      choices: SYSTEM_ARCHITECTURE_CHOICES.map((c) => ({
        value: c.value,
        title: c.title,
        badge: c.badge,
        optionLabel: c.option,
        description: c.description,
        available: c.value === "coherent",
        disabledReason: c.value === "newclassic" ? "Choose 256 MB" : null,
      })),
      requires256MbForChange: true,
    });
    const html = renderSystemArchitectureGroup(installed({ ram_mb: 128 }), false, restrictedPolicy);
    expect(html).not.toMatch(/value="coherent"[^>]*disabled/);
    expect(html).toMatch(/value="newclassic"[^>]*disabled/);
    expect(html).toContain("Choose 256 MB in Mac Memory");
    expect(renderSystemArchitectureGroup(installed(), false, makeArchPolicy())).not.toMatch(/value="newclassic"[^>]*disabled/);
  });
  it("locks the control while the Mac runs", () => {
    const html = renderSystemArchitectureGroup(installed({ system_architecture: "newclassic" }), true, makeArchPolicy({ effective: "newclassic" }));
    expect(html).toMatch(/<fieldset class="configuration-lock-group" disabled aria-describedby="advanced-lock-note"/);
    expect(html).toMatch(/id="setting-system-architecture"[^>]*disabled/);
    expect(selected(html)).toEqual(["newclassic"]);
  });
});

describe("Advanced section", () => {
  it("shows System architecture for a New World Mac and not for an Old World Mac", () => {
    const html = renderSettingsSectionContent(installed(), false, "advanced", context);
    expect(html).toContain("<h3>System architecture</h3>");
    expect(html).toContain('data-help="system-architecture"');
    const oldWorld = renderSettingsSectionContent(installed({ machine_target: "oldworld" }), false, "advanced", context);
    expect(oldWorld).not.toContain("System architecture");
  });
});

describe("New Classic snapshot controls", () => {
  const snap = { taken_at: "1794000000" };
  const revertButton = (html: string) => html.match(/<button[^>]*data-action="revert-newclassic-snapshot"[^>]*>/)?.[0];
  const deleteButton = (html: string) => html.match(/<button[^>]*data-action="delete-newclassic-snapshot"[^>]*>/)?.[0];

  it("are hidden for a Coherent Mac that has never run New Classic", () => {
    const vm = installed({ system_architecture: null });
    expect(newClassicSnapshotState(vm, false).visible).toBe(false);
    expect(renderSystemArchitectureGroup(vm, false)).not.toContain("newclassic-snapshot");
  });

  it("show a disabled revert before the first New Classic session", () => {
    const vm = installed({ system_architecture: "newclassic" });
    const state = newClassicSnapshotState(vm, false);
    expect(state).toMatchObject({ visible: true, canRevert: false, canDelete: false });
    const html = renderSystemArchitectureGroup(vm, false);
    expect(html).toContain("No snapshot yet");
    expect(revertButton(html)).toContain("disabled");
    expect(deleteButton(html)).toContain("disabled");
  });

  it("enable revert and delete when a snapshot exists and the Mac is shut down", () => {
    const vm = installed({ system_architecture: "newclassic", newclassic_snapshot: snap });
    expect(newClassicSnapshotState(vm, false)).toMatchObject({ visible: true, canRevert: true, canDelete: true });
    const html = renderSystemArchitectureGroup(vm, false);
    expect(html).toContain("Revert to before last New Classic session…");
    expect(revertButton(html)).not.toContain("disabled");
    expect(revertButton(html)).toContain('data-id="test.sheepvm"');
    expect(deleteButton(html)).not.toContain("disabled");
    expect(html).toContain("just before the last New Classic session started");
  });

  it("disable both while the Mac is running", () => {
    const vm = installed({ system_architecture: "newclassic", newclassic_snapshot: snap });
    expect(newClassicSnapshotState(vm, true)).toMatchObject({ visible: true, canRevert: false, canDelete: false });
    const html = renderSystemArchitectureGroup(vm, true);
    expect(revertButton(html)).toContain("disabled");
    expect(deleteButton(html)).toContain("disabled");
  });

  it("stay available after switching back to Coherent, since that launch keeps the snapshot", () => {
    const vm = installed({ system_architecture: null, newclassic_snapshot: snap });
    expect(newClassicSnapshotState(vm, false)).toMatchObject({ visible: true, canRevert: true });
  });

  it("never apply to an Old World Mac", () => {
    expect(newClassicSnapshotState(installed({ machine_target: "oldworld", newclassic_snapshot: snap }), false).visible).toBe(false);
  });

  it("renders snapshot visibility and button state directly from backend policy.snapshot (#98 6B)", () => {
    const policy = makeArchPolicy({
      snapshot: {
        visible: true,
        canRevert: false,
        canDelete: true,
        takenAt: "1794000000",
      },
    });
    const html = renderSystemArchitectureGroup(installed({ system_architecture: null, newclassic_snapshot: null }), false, policy);
    expect(html).toContain("newclassic-snapshot");
    expect(revertButton(html)).toContain("disabled");
    expect(deleteButton(html)).not.toContain("disabled");
  });

  it("confirm with words that say what a revert discards and that the snapshot is the last session only", () => {
    expect(NEW_CLASSIC_REVERT_CONFIRM.body).toContain("before the last New Classic session");
    expect(NEW_CLASSIC_REVERT_CONFIRM.body).toContain("Coherent Memory");
    expect(NEW_CLASSIC_REVERT_CONFIRM.body).not.toContain("Routed Memory");
    expect(NEW_CLASSIC_REVERT_CONFIRM.body).toContain("cannot be undone");
    expect(NEW_CLASSIC_DELETE_CONFIRM.body).toContain("disk is not changed");
  });
});
