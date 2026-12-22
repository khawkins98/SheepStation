import { beforeAll, describe, expect, it, vi } from "vitest";
import type { RamPolicyDto, VmProfile } from "../shared/ipc-types.ts";
import { renderRamHelp, renderRamOptions } from "./ram-choice.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let value = "";
      return {
        set textContent(text: string) {
          value = text;
        },
        get innerHTML() {
          return value
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

const qualified = {
  machine_target: "newworld",
  storage_topology: "native-separate-v1",
  newworld_boot_role: "installed",
  system_disk: "/managed/system.dsk",
  ram_mb: 256,
  media_rom: { family: "v02.28" },
} as VmProfile;

function makePolicy(overrides: Partial<RamPolicyDto> = {}): RamPolicyDto {
  return {
    sizes: [64, 128, 256, 512, 768, 1024].map((mb) => ({
      mb,
      available: true,
      unavailableReason: null,
      requiresQualifiedConfig: mb !== 256,
      supportsVmOn: [128, 256, 512, 768].includes(mb),
    })),
    baseUnavailableReason: null,
    helpText:
      "256 MB is the default. 128, 256, 512 and 768 MB support Virtual Memory on Coherent Memory; at 64 MB and 1024 MB Mac OS runs without Virtual Memory.",
    requires256MbForArchChange: false,
    guestVm: {
      choice: "auto",
      onAvailable: true,
      onUnavailableReason: null,
      helpText: "Virtual Memory is a supported Mac OS 9.2.2 feature.",
    },
    ...overrides,
  };
}

describe("backend-driven New World memory rendering (#98 6B)", () => {
  it("renders all backend-qualified sizes and selects the Mac's configured RAM", () => {
    const policy = makePolicy();
    const html = renderRamOptions(qualified, policy);
    expect([...html.matchAll(/value="(\d+)"/g)].map((m) => Number(m[1]))).toEqual([
      64, 128, 256, 512, 768, 1024,
    ]);
    expect(html).not.toContain("disabled");
    expect(html).toContain('<option value="256" selected >256 MB</option>');
  });

  it("disables options marked unavailable by backend policy and displays backend helpText", () => {
    const vmOnPolicy = makePolicy({
      sizes: [64, 128, 256, 512, 768, 1024].map((mb) => ({
        mb,
        available: mb !== 64 && mb !== 1024,
        unavailableReason: mb === 64 || mb === 1024 ? "Requires Virtual Memory Off" : null,
        requiresQualifiedConfig: mb !== 256,
        supportsVmOn: mb !== 64 && mb !== 1024,
      })),
      helpText:
        "With Virtual Memory set to On, Coherent Memory supports 128, 256, 512 or 768 MB. 64 MB and 1024 MB do not support Virtual Memory.",
    });
    const options = renderRamOptions(qualified, vmOnPolicy);
    expect(options).toMatch(/value="64"[^>]*disabled/);
    expect(options).toMatch(/value="1024"[^>]*disabled/);
    for (const ram of [128, 256, 512, 768]) {
      expect(options).not.toMatch(new RegExp(`value="${ram}"[^>]*disabled`));
    }
    expect(renderRamHelp(qualified, vmOnPolicy)).toContain("128, 256, 512 or 768 MB");
  });

  it("renders Old World sizes cleanly with no New World help paragraph", () => {
    const old: VmProfile = { ...qualified, machine_target: "oldworld", ram_mb: 128 };
    const oldPolicy = makePolicy({
      sizes: [64, 128, 256, 512].map((mb) => ({
        mb,
        available: true,
        unavailableReason: null,
        requiresQualifiedConfig: false,
        supportsVmOn: false,
      })),
    });
    expect(renderRamOptions(old, oldPolicy)).not.toContain("disabled");
    expect(renderRamHelp(old, oldPolicy)).toBe("");
  });

  it("keeps safe fallback when backend policy has not arrived yet", () => {
    const html = renderRamOptions({ ...qualified, ram_mb: 512 }, null);
    expect(html).toContain('<option value="512" selected >512 MB</option>');
    expect(html).toMatch(/value="64"[^>]*disabled/);
    expect(html).not.toMatch(/value="256"[^>]*disabled/);
  });
});
