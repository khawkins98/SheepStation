import { beforeAll, describe, expect, it, vi } from "vitest";
import type { MachineTypeStatus, VmProfile } from "../shared/ipc-types.ts";
import {
  currentMachineType,
  machineTypeHelpText,
  renderMachineTypeControl,
} from "./machine-type.ts";

beforeAll(() => {
  vi.stubGlobal("document", {
    createElement: () => {
      let text = "";
      return {
        set textContent(value: string) { text = value; },
        get innerHTML() {
          return text
            .replaceAll("&", "&amp;")
            .replaceAll("<", "&lt;")
            .replaceAll(">", "&gt;")
            .replaceAll('"', "&quot;");
        },
      };
    },
  });
});

function makeMac(over: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "m.sheepvm",
    name: "Test Mac",
    rom_path: "",
    ram_mb: 256,
    disk_paths: ["/tmp/sys.dsk"],
    cd_path: "",
    screen: "win/800/600",
    machine_target: "newworld",
    ati_graphics: true,
    ...over,
  } as VmProfile;
}

describe("settings/machine-type", () => {
  it("preserves legacy absent manifests as Desktop", () => {
    expect(currentMachineType(makeMac())).toBe("desktop");
    expect(currentMachineType(makeMac({ machine_type: "auto" }))).toBe("auto");
    expect(currentMachineType(makeMac({ machine_type: "laptop" }))).toBe("laptop");
    expect(currentMachineType(makeMac({ machine_target: "oldworld", machine_type: "laptop" }))).toBe("desktop");
    expect(currentMachineType(makeMac({ system_architecture: "newclassic", machine_type: "laptop" }))).toBe("desktop");
    expect(currentMachineType(makeMac({ system_architecture: "newclassic", machine_type: "auto" }))).toBe("desktop");
  });

  it("forces Desktop and omits PowerBook selector for New Classic", () => {
    const nc = makeMac({ system_architecture: "newclassic", machine_type: "auto" });
    const status: MachineTypeStatus = {
      configured: "desktop",
      effectiveNextStart: "desktop",
      runningAs: "desktop",
      hostHasInternalBattery: true,
    };
    const html = renderMachineTypeControl(nc, true, status);
    expect(html).not.toContain('id="setting-machine-type"');
    expect(html).toContain("New Classic Macs always emulate a Desktop Power Macintosh.");
  });

  it("renders Automatic effective choice and next-start note when running", () => {
    const vm = makeMac({ machine_type: "laptop" });
    const status: MachineTypeStatus = {
      configured: "laptop",
      effectiveNextStart: "laptop",
      runningAs: "desktop",
      hostHasInternalBattery: false,
    };
    const html = renderMachineTypeControl(vm, true, status);
    expect(html).toContain('id="setting-machine-type"');
    expect(html).not.toContain('disabled');
    expect(html).toContain("Currently running as Desktop (Power Mac); changes apply on next start.");
  });

  it("shows Automatic resolved hardware choice on host", () => {
    const vm = makeMac({ machine_type: "auto" });
    const laptopHost: MachineTypeStatus = {
      configured: "auto",
      effectiveNextStart: "laptop",
      runningAs: null,
      hostHasInternalBattery: true,
    };
    const html = renderMachineTypeControl(vm, false, laptopHost);
    expect(html).toContain("Automatic (Laptop)");
    expect(machineTypeHelpText(vm, false, laptopHost)).toContain("Laptop (PowerBook)");

    const desktopOverrideOnLaptop: MachineTypeStatus = {
      configured: "desktop",
      effectiveNextStart: "desktop",
      runningAs: null,
      hostHasInternalBattery: true,
    };
    const overrideHtml = renderMachineTypeControl(
      makeMac({ machine_type: "desktop" }),
      false,
      desktopOverrideOnLaptop,
    );
    expect(overrideHtml).toContain("Automatic (Laptop)");
  });
});
