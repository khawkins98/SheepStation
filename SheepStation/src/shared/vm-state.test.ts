/**
 * Pins which VM classes get the shared ATA device-1 slot (runtime optical disc, the
 * Software Library, Eject Disc) -- exactly the condition that used to be retyped separately
 * for the Console footer/buttons and the native menu sync, and drifted from the Rust
 * backend's own restatement (`VmProfile::optical_device_topology_reason` in
 * core/src/vm.rs). #920: a combined-disk (legacy) NewWorld Mac was told to wait for "a
 * managed NewWorld installation" to be "verified" -- which it already was -- because device 1
 * is provisioned only by the native-separate-storage boot launch, and the legacy combined-disk
 * boot path never wires up a second ATA device. That is a real launch-path limitation, not a
 * historical artifact this gate can widen away -- see the doc comment on
 * `optical_device_topology_reason` for the launch-path specifics.
 */
import { describe, expect, it } from "vitest";
import type { VmProfile } from "./ipc-types.ts";
import { startupInstallerPath, opticalDeviceReadiness } from "./vm-state.ts";

function baseVm(overrides: Partial<VmProfile> = {}): VmProfile {
  return {
    id: "vm-1",
    name: "Test Mac",
    rom_path: "/rom",
    ram_mb: 512,
    disk_paths: ["/disk.dsk"],
    cd_path: "",
    screen: "1024x768",
    machine_target: "newworld",
    ati_graphics: false,
    ...overrides,
  };
}

describe("opticalDeviceReadiness", () => {
  it("is not ready for an Old World Mac (different CD-ROM driver entirely)", () => {
    const vm = baseVm({ machine_target: "oldworld" });
    expect(opticalDeviceReadiness(vm)).toEqual({ ready: false, reason: "oldworld" });
  });

  it("is ready for an installed legacy combined-disk NewWorld Mac", () => {
    // #1065 keeps this image at device 0 and provisions the same runtime optical device 1.
    const vm = baseVm({
      storage_topology: null,
      installed_partition: 7,
      active_boot_partition: 7,
    });
    expect(opticalDeviceReadiness(vm)).toEqual({ ready: true });
  });

  it("is not ready for a native-separate NewWorld Mac still mid-install", () => {
    const vm = baseVm({
      storage_topology: "native-separate-v1",
      newworld_boot_role: "target-pending",
    });
    expect(opticalDeviceReadiness(vm)).toEqual({ ready: false, reason: "not-installed" });
  });

  it("is ready for a native-separate NewWorld Mac with a verified installed role", () => {
    const vm = baseVm({
      storage_topology: "native-separate-v1",
      newworld_boot_role: "installed",
    });
    expect(opticalDeviceReadiness(vm)).toEqual({ ready: true });
  });
  it.each(["pending", "checking", "incomplete"] as const)("keeps %s setup media separate on the installer role", (os93_setup) => {
    const vm = baseVm({ storage_topology: "native-separate-v1", newworld_boot_role: "installer", os93_setup, installer_media: "/apple.cdr", runtime_optical_media: "/saved.iso" });
    expect(opticalDeviceReadiness(vm)).toEqual({ ready: false, reason: "os93-setup" });
    expect(startupInstallerPath(vm)).toBe("/apple.cdr");
  });
  it.each(["pending", "checking", "incomplete"] as const)("selects optical ownership for installed %s", (os93_setup) => {
    const vm = baseVm({ storage_topology: "native-separate-v1", newworld_boot_role: "installed", os93_setup, installer_media: "/apple.cdr", runtime_optical_media: "/saved.iso" });
    expect(opticalDeviceReadiness(vm)).toEqual(os93_setup === "checking" ? { ready: false, reason: "os93-setup" } : { ready: true });
    expect(startupInstallerPath(vm)).toBe(os93_setup === "checking" ? "/apple.cdr" : null);
  });

});
