import { describe, expect, it } from "vitest";
import rpcRs from "../../src-tauri/src/rpc_client.rs?raw";
import vmWritableVolumesRs from "../../src-tauri/src/vm/writable_volumes.rs?raw";
import {
  invokeIpc,
  type CreateVmRequest,
  type GuestServicesStatus,
  type Sdl3ConsoleEvent,
  type StagedMedia,
  type VmInspectorState,
  type VmProfile,
  type VolumeActionResult,
} from "./ipc-types";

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
      { event: "user_input_observed", seq: 12, kind: "mouse" },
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
      "user_input_observed",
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
      "UserInputObserved",
    ]) {
      expect(eventBlock).toContain(variant);
    }
    expect(eventBlock).toContain("value_str: Option<String>");
  });

  it("enforces exact typed IPC signatures on invokeIpc at compile time (#98 6A)", () => {
    // Type-level check function executed by tsc --noEmit (`pnpm typecheck`), not at runtime.
    const _verifyTypedInvoke = async () => {
      await invokeIpc("print_printed_file", { path: "/tmp/p.pdf", printerName: null, vmId: "vm" });
      await invokeIpc("confirm_app_quit", { confirmedRunningIds: ["vm"] });
      const staged: StagedMedia = await invokeIpc("stage_software", {
        operationId: "op1",
        path: "/tmp/a.sit",
        volumeName: null,
        allowFile: true,
      });
      const classicStaged: StagedMedia = await invokeIpc("stage_classic_software", {
        operationId: "op2",
        ids: ["audion"],
      });
      await invokeIpc("eject_runtime_optical", { id: "vm", expectedPath: null, expectedRunId: 1 });
      const resolvedPath: string = await invokeIpc("resolve_writable_volume_path", {
        id: "vm",
        sourcePath: "/tmp/a.dsk",
        label: "Work",
      });
      const createdWork: VolumeActionResult = await invokeIpc("create_work_disk", {
        id: "vm",
        name: "Work",
        sizeMb: 512,
      });
      const attachedLib: VolumeActionResult = await invokeIpc("attach_library_volume", {
        id: "vm",
        sourcePath: staged.path,
        label: staged.volume,
        readOnly: false,
        sessionOnly: null,
      });
      const attachedClassic: VolumeActionResult = await invokeIpc("attach_classic_software_volume", {
        id: "vm",
        sourcePath: classicStaged.path,
        label: classicStaged.volume,
      });
      const attachedLocal: VolumeActionResult = await invokeIpc("attach_local_writable_volume", {
        id: "vm",
        sourcePath: "/tmp/local.dsk",
        label: "Local",
        readOnly: false,
        sessionOnly: true,
      });
      const attached: VolumeActionResult = await invokeIpc("attach_writable_volume", { id: "vm", path: resolvedPath });
      const detached: VolumeActionResult = await invokeIpc("detach_writable_volume", { id: "vm", path: createdWork.path });
      const forgotten: VolumeActionResult = await invokeIpc("forget_writable_volume", {
        id: "vm",
        path: attachedLib.path,
        deleteImage: false,
      });
      const dropped: VolumeActionResult = await invokeIpc("drop_files_on_volume", {
        id: "vm",
        path: attachedClassic.path,
        files: ["/tmp/a"],
      });
      const handed: VolumeActionResult = await invokeIpc("hand_over_volume", { id: "vm", path: attachedLocal.path });
      const putBack: VolumeActionResult = await invokeIpc("put_volume_back", { id: "vm", path: attached.path });
      const retried: VolumeActionResult = await invokeIpc("retry_retained_put_back", { id: "vm", path: detached.path });
      await invokeIpc("preview_put_back_name_changes", { id: "vm", path: forgotten.path });
      await invokeIpc("apply_put_back_name_changes", { id: "vm", path: dropped.path });
      await invokeIpc("guest_depot", {
        id: "vm",
        token: "tok",
        source: null,
        kind: "updates",
        updateSource: "cached",
        expectedRunId: handed.drive + putBack.drive + retried.drive,
      });
      const gs: GuestServicesStatus | null = await invokeIpc("guest_services_status", { id: "vm" });
      await invokeIpc("save_vm_snapshot", { id: "vm", name: null, resyncRtc: false });
      await invokeIpc("restore_vm_snapshot", {
        id: "vm",
        snapshotId: "snap",
        resyncRtc: false,
        macOverride: null,
        cloneDisks: false,
      });
      await invokeIpc("set_vm_window_frame", {
        id: "vm",
        x: 0,
        y: 0,
        width: 800,
        height: 600,
        setPos: false,
      });
      await invokeIpc("set_vm_fullscreen", { id: "vm", want: true });
      await invokeIpc("rpc_display_resize", { id: "vm", action: 1, ticket: 2, width: 1024, height: 768 });
      const memHex: string = await invokeIpc("rpc_read_memory", { id: "vm", addr: 0, len: 64 });
      const reportPath: string = await invokeIpc("generate_bug_report", { id: "vm", uiScreenshotB64: null });
      const inspector: VmInspectorState = await invokeIpc("get_vm_inspector", { id: "vm" });
      const req: CreateVmRequest = {
        name: "Mac",
        romPath: "/tmp/rom",
        ramMb: 256,
        diskPath: "/tmp/disk",
        diskMode: "create",
        diskSizeGb: 4,
        cdPath: "",
        screen: "win/1024/768",
        osTarget: "macos922",
        machineTarget: "newworld",
      };
      await invokeIpc("create_vm", { request: req });

      // Negative compile-time guards verified by `pnpm typecheck`:
      // @ts-expect-error legacy drifted arg `force` must not compile
      await invokeIpc("confirm_app_quit", { force: true });
      // @ts-expect-error legacy drifted arg `printer` must not compile
      await invokeIpc("print_printed_file", { path: "/tmp/p.pdf", printer: "HP" });
      // @ts-expect-error legacy `rpc_read_memory` returned `number[]`, real command returns `string`
      const _wrongMem: number[] = await invokeIpc("rpc_read_memory", { id: "vm", addr: 0, len: 64 });
      // @ts-expect-error `#[serde(skip)]` field must not exist on VmInspectorState
      void inspector.snapshot_restore_refusal;
      // @ts-expect-error camelCase CreateVmRequest rejects legacy snake_case `ram_mb`
      const _badReq: CreateVmRequest = { ...req, ram_mb: 256 };

      void [gs, memHex, reportPath, _wrongMem, _badReq];
    };
    expect(typeof _verifyTypedInvoke).toBe("function");
  });
});
