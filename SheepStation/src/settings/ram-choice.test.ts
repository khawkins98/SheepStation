import { beforeAll, describe, expect, it, vi } from "vitest";
import type { VmProfile } from "../shared/ipc-types.ts";
import {
  guestVmRamUnavailableReason,
  ramSizeUnavailableReason,
  renderRamHelp,
  renderRamOptions,
  restrictedRamUnavailableReason,
} from "./ram-choice.ts";
import { requiresQualifiedRamConfiguration } from "./ram-policy.ts";

beforeAll(() => {
  vi.stubGlobal("document", { createElement: () => {
    let value = "";
    return {
      set textContent(text: string) { value = text; },
      get innerHTML() { return value.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;"); },
    };
  } });
});
const qualified = { machine_target: "newworld", storage_topology: "native-separate-v1",
  newworld_boot_role: "installed", system_disk: "/managed/system.dsk", ram_mb: 256,
  media_rom: { family: "v02.28" } } as VmProfile;

describe("bounded New World memory choices", () => {
  it("offers all qualified sizes only for the installed automatic-ROM contract", () => {
    expect(restrictedRamUnavailableReason(qualified)).toBeNull();
    expect([...renderRamOptions(qualified).matchAll(/value="(\d+)"/g)].map(m => Number(m[1])))
      .toEqual([64, 128, 256, 512, 768, 1024]);
    expect(renderRamOptions(qualified)).not.toContain("disabled");
    for (const changed of [{ storage_topology: null }, { newworld_boot_role: "installer" },
      { system_disk: null }, { system_disk: "" }, { os_target: "macos921" },
      { media_rom: null }, { media_rom: { family: "v02.27" } },
      { rom_override: "custom.rom" },
      { system_architecture: "newclassic" }]) {
      const vm = { ...qualified, ...changed } as VmProfile;
      expect(restrictedRamUnavailableReason(vm)).not.toBeNull();
      const options = renderRamOptions(vm);
      for (const ram of [64, 128, 512, 768, 1024]) expect(options).toMatch(new RegExp(`value="${ram}"[^>]*disabled`));
      expect(options).not.toMatch(/value="256"[^>]*disabled/);
    }
  });
  it("admits 128, 256, 512 and 768 MB under Coherent Virtual Memory while rejecting 64 MB, 1024 MB and New Classic", () => {
    const coherentVmOn = { ...qualified, guest_virtual_memory: true } as VmProfile;
    expect(restrictedRamUnavailableReason(coherentVmOn)).toBeNull();
    expect(ramSizeUnavailableReason(coherentVmOn, 64)).toContain("64 MB does not support Virtual Memory");
    expect(ramSizeUnavailableReason(coherentVmOn, 1024)).toContain("1024 MB does not support Virtual Memory");
    // #3451: Follow Mac OS (absent) and an explicit Off both admit 64 MB and 1024 MB.
    for (const guest_virtual_memory of [undefined, null, false]) {
      expect(ramSizeUnavailableReason({ ...qualified, guest_virtual_memory } as VmProfile, 64)).toBeNull();
      expect(ramSizeUnavailableReason({ ...qualified, guest_virtual_memory } as VmProfile, 1024)).toBeNull();
    }
    for (const ram of [128, 256, 512, 768]) {
      expect(ramSizeUnavailableReason(coherentVmOn, ram)).toBeNull();
      expect(guestVmRamUnavailableReason({ ...qualified, ram_mb: ram })).toBeNull();
    }
    expect(guestVmRamUnavailableReason({ ...qualified, ram_mb: 64 })).toContain("64 MB");
    expect(guestVmRamUnavailableReason({ ...qualified, ram_mb: 1024 })).toContain("1024 MB");
    const options = renderRamOptions(coherentVmOn);
    expect(options).toMatch(/value="64"[^>]*disabled/);
    expect(options).toMatch(/value="1024"[^>]*disabled/);
    for (const ram of [128, 256, 512, 768]) expect(options).not.toMatch(new RegExp(`value="${ram}"[^>]*disabled`));
    expect(renderRamHelp(coherentVmOn)).toContain("128, 256, 512 or 768 MB");

    const newclassicVm = { ...qualified, system_architecture: "newclassic" } as VmProfile;
    const newclassicOptions = renderRamOptions(newclassicVm);
    for (const ram of [64, 128, 512, 768, 1024]) expect(newclassicOptions).toMatch(new RegExp(`value="${ram}"[^>]*disabled`));
    expect(newclassicOptions).not.toMatch(/value="256"[^>]*disabled/);
    expect(ramSizeUnavailableReason(newclassicVm, 256)).toBeNull();
    expect(guestVmRamUnavailableReason({ ...qualified, system_architecture: "newclassic", ram_mb: 128 })).not.toBeNull();
    expect(guestVmRamUnavailableReason({ ...qualified, system_architecture: "newclassic", ram_mb: 256 })).toContain("New Classic");
  });
  it("keeps Old World choices independent and identifies every restricted New World choice", () => {
    for (const ram of [64, 128, 256, 512, 768, 1024]) {
      const vm = { ...qualified, ram_mb: ram };
      expect(requiresQualifiedRamConfiguration(vm)).toBe(ram !== 256);
      const old: VmProfile = { ...vm, machine_target: "oldworld" };
      expect(requiresQualifiedRamConfiguration(old)).toBe(false);
      expect(renderRamOptions(old)).not.toContain("disabled");
    }
  });
});
