import { describe, expect, it } from "vitest";
import rpcRs from "../../src-tauri/src/rpc_client.rs?raw";
import vmWritableVolumesRs from "../../src-tauri/src/vm/writable_volumes.rs?raw";
import type { Sdl3ConsoleEvent, VmProfile } from "./ipc-types";

describe("ipc-types parity with Rust serde payloads", () => {
  it("accepts all WritableVolume kinds and optional Rust fields on VmProfile", () => {
    const profile: VmProfile = {
      id: "parity.sheepvm",
      name: "Parity Mac",
      rom_path: "/tmp/rom",
      ram_mb: 512,
      disk_paths: [],
      cd_path: "",
      screen: "win/1024/768",
      machine_target: "newworld",
      ati_graphics: true,
      writable_volumes: [
        {
          path: "/tmp/work.dsk",
          kind: "work-disk",
          label: "Work",
          read_only: false,
          attach_at_start: true,
          handover_dir: null,
          retained_handover_dir: null,
          retained_baseline_sha256: null,
          host_ownership_uncertain: false,
          source_path: null,
          source_sha256: null,
          bytes: 536870912,
          session_only: false,
        },
        {
          path: "/tmp/session-app.dsk",
          kind: "local",
          label: "Local Session App",
          read_only: false,
          attach_at_start: true,
          host_ownership_uncertain: true,
          bytes: 134217728,
          session_only: true,
        },
      ],
    };

    expect(profile.writable_volumes).toHaveLength(2);
    expect(profile.writable_volumes?.[1].kind).toBe("local");
    expect(profile.writable_volumes?.[1].host_ownership_uncertain).toBe(true);
    expect(profile.writable_volumes?.[1].session_only).toBe(true);
  });

  it("accepts every ConsoleEvent payload serialized by src-tauri/src/rpc_client.rs", () => {
    const sampleEvents: Sdl3ConsoleEvent[] = [
      { event: "close_requested", seq: 1 },
      { event: "resize_requested", seq: 2, width: 1024, height: 768 },
      { event: "files_dropped", seq: 3, paths: ["/tmp/Installer.iso"] },
      { event: "focus_changed", seq: 4, focused: true },
      { event: "menu_action", seq: 5, action: "restart" },
      { event: "sleep_state", seq: 6, sleeping: true },
      {
        event: "guest_settings_action",
        seq: 7,
        kind: "set_choice",
        target: "printer_mode",
        value: null,
        value_str: "pdf",
      },
      { event: "hibernate_requested", seq: 8 },
      { event: "guest_ready", seq: 9, ticks: 1200 },
      { event: "guest_tools_installed", seq: 10, disc: 12, cert: true, tz: true },
      { event: "hang_state", seq: 11, hanging: true, reason: "masked_dec_10s" },
    ];

    expect(sampleEvents.map((ev) => ev.event)).toEqual([
      "close_requested",
      "resize_requested",
      "files_dropped",
      "focus_changed",
      "menu_action",
      "sleep_state",
      "guest_settings_action",
      "hibernate_requested",
      "guest_ready",
      "guest_tools_installed",
      "hang_state",
    ]);
  });

  it("stays aligned with WritableVolume fields in vm/writable_volumes.rs and ConsoleEvent in rpc_client.rs", () => {
    const writableBlock = vmWritableVolumesRs.match(/pub struct WritableVolume \{([\s\S]*?)\n\}/)?.[1] ?? "";
    for (const field of [
      "path",
      "kind",
      "label",
      "read_only",
      "attach_at_start",
      "handover_dir",
      "retained_handover_dir",
      "retained_baseline_sha256",
      "host_ownership_uncertain",
      "source_path",
      "source_sha256",
      "bytes",
      "session_only",
    ]) {
      expect(writableBlock).toContain(`pub ${field}:`);
    }
    expect(vmWritableVolumesRs).toContain('pub const WRITABLE_VOLUME_LOCAL: &str = "local";');

    const eventBlock = rpcRs.match(/pub enum ConsoleEvent \{([\s\S]*?)\n\}/)?.[1] ?? "";
    for (const variant of [
      "CloseRequested",
      "ResizeRequested",
      "FilesDropped",
      "FocusChanged",
      "MenuAction",
      "SleepState",
      "GuestSettingsAction",
      "HibernateRequested",
      "GuestReady",
      "GuestToolsInstalled",
      "HangState",
    ]) {
      expect(eventBlock).toContain(variant);
    }
    expect(eventBlock).toContain("value_str: Option<String>");
  });
});
