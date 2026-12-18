import { describe, expect, it } from "vitest";
import mainTs from "../main.ts?raw";
import * as choiceModule from "./guest-vm-choice.ts";
import {
  GUEST_VM_HELP_BASE,
  guestVmChoice,
  guestVmHelp,
  guestVmOn,
  planLegacyGuestVmMigration,
  renderGuestVmOptions,
  resolveGuestVmChange,
  withoutGuestVmPair,
} from "./guest-vm-choice.ts";
import type { VmProfile } from "../shared/ipc-types.ts";

/**
 * The per-Mac Virtual Memory setting (#2503), owned by the Mac's manifest, with three meanings
 * since #3451: absent is Follow Mac OS (the default), true is On, false is an explicit Off. What
 * must hold: existing manifests map without a rewrite (absent follows Mac OS, true stays On, and
 * only a deliberate false is Off); no choice is gated by a warning; the 64 MB policy keeps On
 * unavailable; and the one-time move out of the old webview store never overrides a choice.
 */
const PAIR_ON = { NS_M18_GUEST_VM_OFF: "0", NS_M18_VECTOR_LANE: "0" };
const newWorld = (guest_virtual_memory?: boolean | null) => ({ machine_target: "newworld", guest_virtual_memory });
const eligible = (overrides: Partial<VmProfile> = {}) => ({
  id: "vm", name: "Mac", machine_target: "newworld", ram_mb: 256, storage_topology: "native-separate-v1",
  newworld_boot_role: "installed", system_disk: "/managed/system.dsk", media_rom: { family: "v02.28" },
  ...overrides,
}) as VmProfile;

describe("guestVmChoice (#3451 migration of existing manifests)", () => {
  it("reads an absent or null field as Follow Mac OS, the new default", () => {
    // Before #3451, Off was stored as absence, so absence also covers a Mac whose user picked
    // the old Off. It follows Mac OS now; the guest's own Memory control panel still decides.
    expect(guestVmChoice({})).toBe("auto");
    expect(guestVmChoice({ guest_virtual_memory: null })).toBe("auto");
  });
  it("keeps an explicit true On and an explicit false Off", () => {
    expect(guestVmChoice({ guest_virtual_memory: true })).toBe("on");
    expect(guestVmChoice({ guest_virtual_memory: false })).toBe("off");
  });
  it("treats only an explicit On as On for the RAM and New Classic restrictions", () => {
    expect(guestVmOn({})).toBe(false);
    expect(guestVmOn({ guest_virtual_memory: null })).toBe(false);
    expect(guestVmOn({ guest_virtual_memory: false })).toBe(false);
    expect(guestVmOn({ guest_virtual_memory: true })).toBe(true);
  });
});

describe("resolveGuestVmChange", () => {
  it("saves every change directly, with no confirmation", () => {
    expect(resolveGuestVmChange("auto", "on")).toBe("on");
    expect(resolveGuestVmChange("auto", "off")).toBe("off");
    expect(resolveGuestVmChange("on", "auto")).toBe("auto");
    expect(resolveGuestVmChange("off", "on")).toBe("on");
    expect(resolveGuestVmChange("on", "off")).toBe("off");
  });
  it("changes nothing when the value is already stored or not one of the three", () => {
    for (const value of ["auto", "on", "off"] as const) expect(resolveGuestVmChange(value, value)).toBeNull();
    for (const bad of ["", "true", "follow", "On"]) expect(resolveGuestVmChange("auto", bad)).toBeNull();
  });
});

describe("the experimental warning is gone (#3451)", () => {
  it("exports no warning and main.ts asks nothing before saving Virtual Memory", () => {
    expect("GUEST_VM_ON_WARNING" in choiceModule).toBe(false);
    expect(mainTs).not.toContain("guest-vm-on-confirm");
    expect(mainTs).not.toContain("GUEST_VM_ON_WARNING");
    const apply = mainTs.slice(mainTs.indexOf("async function applyGuestVmSetting"), mainTs.indexOf("async function applyGuestVmSetting") + 900);
    expect(apply).not.toContain("askConfirm");
  });
  it("describes Virtual Memory as supported, with its cost, and never as experimental", () => {
    expect(GUEST_VM_HELP_BASE).toContain("supported Mac OS 9.2.2 feature");
    expect(GUEST_VM_HELP_BASE).toContain("Memory control panel");
    expect(GUEST_VM_HELP_BASE).toContain("about 11% more host instructions");
    for (const vm of [eligible(), eligible({ ram_mb: 64 }), eligible({ guest_virtual_memory: true })]) {
      const text = `${guestVmHelp(vm)} ${renderGuestVmOptions(vm)}`;
      expect(text).not.toMatch(/experimental|research|may crash|recommended/i);
    }
  });
});

describe("renderGuestVmOptions and help (#3379 RAM policy)", () => {
  it("offers Follow Mac OS (default), On and Off, selecting the stored meaning", () => {
    expect(renderGuestVmOptions(eligible())).toMatch(/<option value="auto" selected>Follow Mac OS \(default\)<\/option>/);
    expect(renderGuestVmOptions(eligible({ guest_virtual_memory: true }))).toMatch(/<option value="on" selected\s*>On<\/option>/);
    expect(renderGuestVmOptions(eligible({ guest_virtual_memory: false }))).toMatch(/<option value="off" selected>Off<\/option>/);
  });
  it("keeps On unavailable at 64 MB and explains it, while Follow and Off stay available", () => {
    const html = renderGuestVmOptions(eligible({ ram_mb: 64 }));
    expect(html).toMatch(/value="on"[^>]*disabled/);
    expect(html).not.toMatch(/value="auto"[^>]*disabled/);
    expect(html).not.toMatch(/value="off"[^>]*disabled/);
    expect(guestVmHelp(eligible({ ram_mb: 64 }))).toContain("not available at 64 MB");
  });
  it("allows On at 128, 256, 512 and 768 MB on Coherent Memory", () => {
    for (const ram_mb of [128, 256, 512, 768]) {
      expect(renderGuestVmOptions(eligible({ ram_mb }))).not.toMatch(/value="on"[^>]*disabled/);
      expect(guestVmHelp(eligible({ ram_mb }))).toBe(GUEST_VM_HELP_BASE);
    }
  });
  it("migrates a legacy saved routed architecture to Coherent Memory for Virtual Memory", () => {
    expect(renderGuestVmOptions(eligible({ ram_mb: 128, system_architecture: "routed" as never }))).not.toMatch(/value="on"[^>]*disabled/);
    expect(guestVmHelp(eligible({ system_architecture: "routed" as never }))).toBe(GUEST_VM_HELP_BASE);
  });
  it("says Follow Mac OS does not turn it on with another ROM or under New Classic", () => {
    expect(guestVmHelp(eligible({ media_rom: { family: "v02.27" } } as Partial<VmProfile>))).toContain("Mac OS 9.2.2's own ROM");
    expect(guestVmHelp(eligible({ system_architecture: "newclassic" }))).toContain("New Classic does not support");
  });
  it("disables On at 256 MB under New Classic while keeping Follow Mac OS and Off selectable", () => {
    const newclassic256 = eligible({ system_architecture: "newclassic", ram_mb: 256 });
    const html = renderGuestVmOptions(newclassic256);
    expect(html).toMatch(/value="on"[^>]*disabled/);
    expect(html).not.toMatch(/value="auto"[^>]*disabled/);
    expect(html).not.toMatch(/value="off"[^>]*disabled/);

    // Even if a pre-fix manifest saved guest_virtual_memory=true on 256 MB New Classic, On stays
    // shown as selected+disabled while Follow Mac OS and Off remain selectable so the user can recover.
    const stuckHtml = renderGuestVmOptions({ ...newclassic256, guest_virtual_memory: true });
    expect(stuckHtml).toMatch(/<option value="on" selected\s+disabled>On<\/option>/);
    expect(stuckHtml).not.toMatch(/value="auto"[^>]*disabled/);
    expect(stuckHtml).not.toMatch(/value="off"[^>]*disabled/);
  });
});

describe("planLegacyGuestVmMigration", () => {
  it("does nothing when the old store has no pair (every Mac that never used Diagnostics)", () => {
    expect(planLegacyGuestVmMigration(null, newWorld())).toBe("none");
    expect(planLegacyGuestVmMigration({}, newWorld())).toBe("none");
    expect(planLegacyGuestVmMigration({ NS_JIT_VERIFY: "1" }, newWorld())).toBe("none");
  });

  it("moves a stored On into a manifest that is still Follow Mac OS, then clears the store", () => {
    expect(planLegacyGuestVmMigration(PAIR_ON, newWorld())).toBe("set-on-then-clear");
    expect(planLegacyGuestVmMigration(PAIR_ON, newWorld(null))).toBe("set-on-then-clear");
  });

  it("only clears when the manifest already holds a choice (On, or a deliberate #3451 Off)", () => {
    expect(planLegacyGuestVmMigration(PAIR_ON, newWorld(true))).toBe("clear");
    expect(planLegacyGuestVmMigration(PAIR_ON, newWorld(false))).toBe("clear");
  });

  it("never turns a Mac On from a half-set pair or for an Old World Mac", () => {
    expect(planLegacyGuestVmMigration({ NS_M18_GUEST_VM_OFF: "0" }, newWorld())).toBe("clear");
    expect(planLegacyGuestVmMigration({ ...PAIR_ON, NS_M18_VECTOR_LANE: "1" }, newWorld())).toBe("clear");
    expect(planLegacyGuestVmMigration(PAIR_ON, { machine_target: "oldworld" })).toBe("clear");
  });

  it("is idempotent: after clearing, the same store plans nothing", () => {
    const cleared = withoutGuestVmPair({ ...PAIR_ON, NS_JIT_VERIFY: "1" });
    expect(cleared).toEqual({ NS_JIT_VERIFY: "1" });
    expect(planLegacyGuestVmMigration(cleared, newWorld(true))).toBe("none");
  });
});
